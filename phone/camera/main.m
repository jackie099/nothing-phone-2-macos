/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* PongCamera: the CoreMediaIO camera extension of the phone. Three devices, front, back and main, each with one stream, six formats,
 * 30 pictures a second. One of them runs at a time: starting another one is refused with "busy", at once and without disturbing the first. launchd
 * starts it for com.apple.cmio.registerassistantservice, the way it starts Apple's UVCAssistant (org.unixnu.pong.camera.plist).
 * CoreMediaIO keeps the client list, starts the stream for the first client and stops it after the last one, and lets a client
 * have pictures only when the user allowed it the camera (it asks tccd with the client's audit token, in this process).
 *
 *   PongCamera           the service
 *   PongCamera --bench   no service, no sensor: how long this machine needs for a picture of each format; writes nothing.
 *                        The verdict is about the conversions alone
 *   PongCamera --sensor SECONDS [FORMAT [front|main]]   root, no service: runs a sensor and prints numbers about its pictures; keeps none.
 *                        FORMAT is a line of --bench, from 0
 *
 * While /private/var/tmp/pong-camera-picture.pause exists, a camera that starts shows the pictures without the noise reduction. */
#import <CoreMedia/CoreMedia.h>
#import <CoreMediaIO/CMIOExtension.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#include <errno.h>
#include <os/log.h>
#include <pthread.h>
#include <stdatomic.h>
#include "develop.h"
#include "sensor.h"

enum { FPS = 30, MAX_BUFFERS = 8, BUILT_IN = 'bltn' /* kIOAudioDeviceTransportTypeBuiltIn */ };
/* The first one is what a client gets that does not choose. 420v first: apps show and encode it without a conversion. */
enum { FORMATS = 6 };
static const struct format { uint32_t w, h; enum pong_pixels pixels; } kFormats[PONG_CAMERAS][FORMATS] = {
    [PONG_BACK] = { { 1280, 720, PONG_420V }, { 1280, 720, PONG_BGRA }, { 2032, 1536, PONG_420V },
                    { 2032, 1536, PONG_BGRA }, { 640, 480, PONG_420V }, { 640, 480, PONG_BGRA } },
    /* The sizes of a Mac's own front camera. */
    [PONG_FRONT] = { { 1280, 720, PONG_420V }, { 1280, 720, PONG_BGRA }, { 1920, 1080, PONG_420V },
                     { 1920, 1080, PONG_BGRA }, { 640, 480, PONG_420V }, { 640, 480, PONG_BGRA } },
    [PONG_MAIN] = { { 1280, 720, PONG_420V }, { 1280, 720, PONG_BGRA }, { 1920, 1080, PONG_420V },
                    { 1920, 1080, PONG_BGRA }, { 640, 480, PONG_420V }, { 640, 480, PONG_BGRA } },
};
static const char *word_of(enum pong_pixels p) { return p == PONG_BGRA ? "BGRA" : "420v"; }
static os_log_t gLog;
static NSArray *gKeep;  /* the sources: CoreMediaIO holds them weakly */

static OSType fourcc(enum pong_pixels p) { return p == PONG_BGRA ? kCVPixelFormatType_32BGRA : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange; }
static NSDictionary *seconds(int32_t per) { return CFBridgingRelease(CMTimeCopyAsDictionary(CMTimeMake(1, per), NULL)); }

/* BT.709 for every size, and said so in the format and on every picture. */
static NSDictionary *colours(enum pong_pixels p)
{
    NSMutableDictionary *d = [@{ (id)kCVImageBufferColorPrimariesKey : (id)kCVImageBufferColorPrimaries_ITU_R_709_2,
                                 (id)kCVImageBufferTransferFunctionKey : (id)kCVImageBufferTransferFunction_ITU_R_709_2 } mutableCopy];
    if (p == PONG_420V) d[(id)kCVImageBufferYCbCrMatrixKey] = (id)kCVImageBufferYCbCrMatrix_ITU_R_709_2;
    return d;
}

static CVPixelBufferPoolRef pool_of(const struct format *f) CF_RETURNS_RETAINED
{
    CVPixelBufferPoolRef pool = NULL;
    CVPixelBufferPoolCreate(NULL, NULL, (__bridge CFDictionaryRef)@{
        (id)kCVPixelBufferPixelFormatTypeKey : @(fourcc(f->pixels)), (id)kCVPixelBufferWidthKey : @(f->w), (id)kCVPixelBufferHeightKey : @(f->h), (id)kCVPixelBufferIOSurfacePropertiesKey : @{} }, &pool);
    return pool;
}

/* The next picture of an open source in a buffer of the pool. 0, ENOBUFS (the clients hold all of them), or next()'s error. */
static int take(struct pong_frame_source *source, const struct format *f, CVPixelBufferPoolRef pool, struct pong_stamp *stamp, CVPixelBufferRef *out)
{
    CVPixelBufferRef b = NULL;
    if (CVPixelBufferPoolCreatePixelBufferWithAuxAttributes(NULL, pool, (__bridge CFDictionaryRef)@{
            (id)kCVPixelBufferPoolAllocationThresholdKey : @(MAX_BUFFERS) }, &b)) return ENOBUFS;
    CVPixelBufferLockBaseAddress(b, 0);
    struct pong_picture p = { f->pixels, f->w, f->h, { 0 }, { 0 } };
    if (CVPixelBufferIsPlanar(b)) {
        for (int i = 0; i < 2; i++) p.plane[i] = CVPixelBufferGetBaseAddressOfPlane(b, i), p.stride[i] = CVPixelBufferGetBytesPerRowOfPlane(b, i);
    } else {
        p.plane[0] = CVPixelBufferGetBaseAddress(b), p.stride[0] = CVPixelBufferGetBytesPerRow(b);
    }
    const int error = source->next(source, &p, stamp, 100);
    CVPixelBufferUnlockBaseAddress(b, 0);
    if (error) return CVPixelBufferRelease(b), error;
    CVBufferSetAttachments(b, (__bridge CFDictionaryRef)colours(p.pixels), kCVAttachmentMode_ShouldPropagate);
    *out = b;
    return 0;
}

@interface PongStream : NSObject <CMIOExtensionStreamSource>
@property(nonatomic, weak) CMIOExtensionStream *stream;
@end
/* The one stream that has the camera hardware. It lets go when its thread is done, whoever ended it. */
static NSCondition *gFree;
static PongStream *gUser;

@implementation PongStream {
    struct pong_frame_source *_source;
    const struct format *_kinds;
    NSArray<CMIOExtensionStreamFormat *> *_formats;
    _Atomic NSUInteger _format;
    _Atomic bool _run;
    dispatch_semaphore_t _opened, _ended;
    int _refused;  /* why the source did not open at the start */
}
- (instancetype)initWithSource:(struct pong_frame_source *)source formats:(const struct format *)kinds
{
    self = [super init];
    if (!gFree) gFree = [NSCondition new];  /* main() makes all streams before anything runs */
    _source = source, _kinds = kinds;
    _opened = dispatch_semaphore_create(0), _ended = dispatch_semaphore_create(0);
    NSMutableArray *all = [NSMutableArray array];
    for (int i = 0; i < FORMATS; i++) {
        CMVideoFormatDescriptionRef d = NULL;
        CMVideoFormatDescriptionCreate(NULL, fourcc(kinds[i].pixels), kinds[i].w, kinds[i].h, (__bridge CFDictionaryRef)colours(kinds[i].pixels), &d);
        [all addObject:[CMIOExtensionStreamFormat streamFormatWithFormatDescription:d maxFrameDuration:CMTimeMake(1, FPS)
                                                                   minFrameDuration:CMTimeMake(1, FPS) validFrameDurations:nil]];
        CFRelease(d);
    }
    _formats = all;
    return self;
}
- (NSArray<CMIOExtensionStreamFormat *> *)formats { return _formats; }
- (NSSet<CMIOExtensionProperty> *)availableProperties
{
    return [NSSet setWithObjects:CMIOExtensionPropertyStreamActiveFormatIndex, CMIOExtensionPropertyStreamFrameDuration,
                                 CMIOExtensionPropertyStreamMaxFrameDuration, nil];
}
- (CMIOExtensionStreamProperties *)streamPropertiesForProperties:(NSSet<CMIOExtensionProperty> *)wanted error:(NSError **)error
{
    CMIOExtensionStreamProperties *p = [CMIOExtensionStreamProperties streamPropertiesWithDictionary:@{}];
    if ([wanted containsObject:CMIOExtensionPropertyStreamActiveFormatIndex]) p.activeFormatIndex = @(_format);
    if ([wanted containsObject:CMIOExtensionPropertyStreamFrameDuration]) p.frameDuration = seconds(FPS);
    if ([wanted containsObject:CMIOExtensionPropertyStreamMaxFrameDuration]) p.maxFrameDuration = seconds(FPS);
    return p;
}
/* CoreMediaIO reads the properties again after this and tells the clients. The worker follows a new format with the next picture. */
- (BOOL)setStreamProperties:(CMIOExtensionStreamProperties *)p error:(NSError **)error
{
    if (!p.activeFormatIndex) return YES;  /* there is one frame rate */
    if (p.activeFormatIndex.unsignedIntegerValue >= FORMATS) {
        if (error) *error = [NSError errorWithDomain:NSPOSIXErrorDomain code:EINVAL userInfo:nil];
        return NO;
    }
    _format = p.activeFormatIndex.unsignedIntegerValue;
    return YES;
}
/* Not the decision about privacy: after a YES CoreMediaIO still asks tccd about this client before it gets a picture. */
- (BOOL)authorizedToStartStreamForClient:(CMIOExtensionClient *)client
{
    os_log(gLog, "client %d %{public}@", client.pid, client.signingID);
    return YES;
}
/* False: another camera runs. If it is only on its way down, as when an app changes from one to the other, wait for that. */
- (bool)claim
{
    NSDate *late = [NSDate dateWithTimeIntervalSinceNow:3];
    [gFree lock];
    while (gUser && !gUser->_run && [gFree waitUntilDate:late]);
    const bool mine = !gUser;
    if (mine) gUser = self, _run = true;
    [gFree unlock];
    return mine;
}
- (void)letGo
{
    [gFree lock];
    gUser = nil;
    [gFree broadcast];
    [gFree unlock];
}
- (BOOL)startStreamAndReturnError:(NSError **)error
{
    if (![self claim]) {
        os_log(gLog, "%{public}s: refused, another camera runs", _source->name);
        if (error) *error = [NSError errorWithDomain:NSPOSIXErrorDomain code:EBUSY userInfo:nil];
        return NO;
    }
    NSThread *t = [[NSThread alloc] initWithTarget:self selector:@selector(work) object:nil];
    t.qualityOfService = NSQualityOfServiceUserInteractive;
    t.name = @"pictures";
    [t start];
    dispatch_semaphore_wait(_opened, DISPATCH_TIME_FOREVER);
    if (!_refused) return YES;
    dispatch_semaphore_wait(_ended, DISPATCH_TIME_FOREVER);
    _run = false;  /* so that a stop after this does not wait for an end that has been */
    if (error) *error = [NSError errorWithDomain:NSPOSIXErrorDomain code:_refused userInfo:nil];
    return NO;
}
- (BOOL)stopStreamAndReturnError:(NSError **)error
{
    if (!atomic_exchange(&_run, false)) return YES;  /* was never started */
    dispatch_semaphore_wait(_ended, DISPATCH_TIME_FOREVER);
    return YES;
}
- (void)work
{
    uint64_t sent = 0, lost = 0, full = 0;
    bool first = true;
    int error;
    do {
        const NSUInteger format = _format;
        const struct format *const f = &_kinds[format];
        CVPixelBufferPoolRef pool = pool_of(f);
        error = pool ? _source->open(_source, f->pixels, f->w, f->h, FPS) : ENOMEM;
        os_log(gLog, "%{public}s %ux%u %{public}s: %d", _source->name, f->w, f->h, word_of(f->pixels), error);
        const bool open = !error;
        if (first) _refused = error, dispatch_semaphore_signal(_opened);
        first = false;
        uint64_t expected = 0;
        while (!error && _run && _format == format) @autoreleasepool {
            struct pong_stamp stamp;
            CVPixelBufferRef b = NULL;
            const int e = take(_source, f, pool, &stamp, &b);
            if (e == ENOBUFS) { full++; usleep(5000); continue; }
            if (e == ETIMEDOUT) continue;
            if (e) { error = e; os_log_error(gLog, "the source failed: %d", e); break; }
            const bool gap = stamp.number != expected;
            lost += stamp.number - expected, expected = stamp.number + 1;
            [self send:b stamp:stamp after:gap];
            CVPixelBufferRelease(b);
            sent++;
        }
        if (open) _source->close(_source);
        CVPixelBufferPoolRelease(pool);
    } while (!error && _run);
    os_log(gLog, "stopped: %llu sent, %llu lost, %llu times no free buffer", sent, lost, full);
    [self letGo];
    dispatch_semaphore_signal(_ended);
}
- (void)send:(CVPixelBufferRef)b stamp:(struct pong_stamp)stamp after:(bool)gap
{
    CMVideoFormatDescriptionRef d = NULL;
    CMSampleBufferRef s = NULL;
    const CMSampleTimingInfo t = { CMTimeMake(1, FPS), CMTimeMake((int64_t)stamp.host_ns, NSEC_PER_SEC), kCMTimeInvalid };
    CMVideoFormatDescriptionCreateForImageBuffer(NULL, b, &d);
    if (d && !CMSampleBufferCreateReadyWithImageBuffer(NULL, b, d, &t, &s))
        [self.stream sendSampleBuffer:s discontinuity:gap ? CMIOExtensionStreamDiscontinuityFlagSampleDropped : CMIOExtensionStreamDiscontinuityFlagNone
                hostTimeInNanoseconds:stamp.host_ns];
    if (s) CFRelease(s);
    if (d) CFRelease(d);
}
@end

@interface PongDevice : NSObject <CMIOExtensionDeviceSource>
@end
@implementation PongDevice {
    unsigned _camera;
}
- (instancetype)initWithCamera:(unsigned)camera { self = [super init]; _camera = camera; return self; }
- (NSSet<CMIOExtensionProperty> *)availableProperties
{
    return [NSSet setWithObjects:CMIOExtensionPropertyDeviceModel, CMIOExtensionPropertyDeviceTransportType,
                                 CMIOExtensionPropertyDeviceCanBeDefaultInputDevice, nil];
}
- (CMIOExtensionDeviceProperties *)devicePropertiesForProperties:(NSSet<CMIOExtensionProperty> *)wanted error:(NSError **)error
{
    CMIOExtensionDeviceProperties *p = [CMIOExtensionDeviceProperties devicePropertiesWithDictionary:@{}];
    if ([wanted containsObject:CMIOExtensionPropertyDeviceModel]) p.model = [@"pong " stringByAppendingString:@(pong_cameras[_camera].word)];
    if ([wanted containsObject:CMIOExtensionPropertyDeviceTransportType]) p.transportType = @(BUILT_IN);
    if ([wanted containsObject:CMIOExtensionPropertyDeviceCanBeDefaultInputDevice])
        [p setPropertyState:[CMIOExtensionPropertyState propertyStateWithValue:@(_camera == PONG_FRONT)] forProperty:CMIOExtensionPropertyDeviceCanBeDefaultInputDevice];
    return p;
}
- (BOOL)setDeviceProperties:(CMIOExtensionDeviceProperties *)p error:(NSError **)error { return YES; }
@end

@interface PongProvider : NSObject <CMIOExtensionProviderSource>
@end
@implementation PongProvider
- (NSSet<CMIOExtensionProperty> *)availableProperties
{
    return [NSSet setWithObjects:CMIOExtensionPropertyProviderName, CMIOExtensionPropertyProviderManufacturer, nil];
}
- (CMIOExtensionProviderProperties *)providerPropertiesForProperties:(NSSet<CMIOExtensionProperty> *)wanted error:(NSError **)error
{
    CMIOExtensionProviderProperties *p = [CMIOExtensionProviderProperties providerPropertiesWithDictionary:@{}];
    if ([wanted containsObject:CMIOExtensionPropertyProviderName]) p.name = @"PongCamera";
    if ([wanted containsObject:CMIOExtensionPropertyProviderManufacturer]) p.manufacturer = @"UniXNU pong";
    return p;
}
- (BOOL)setProviderProperties:(CMIOExtensionProviderProperties *)p error:(NSError **)error { return YES; }
- (BOOL)connectClient:(CMIOExtensionClient *)client error:(NSError **)error { return YES; }
- (void)disconnectClient:(CMIOExtensionClient *)client {}
@end

static int bench(struct pong_frame_source *source)
{
    int bad = 0;
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);  /* as the service's thread: exact timers */
    for (const struct format *f = kFormats[PONG_FRONT]; f < kFormats[PONG_FRONT] + FORMATS; f++) @autoreleasepool {
        enum { N = 60 };
        CVPixelBufferPoolRef pool = pool_of(f);
        struct pong_stamp first = { 0 }, stamp = { 0 };
        int n = 0, error = pool ? source->open(source, f->pixels, f->w, f->h, FPS) : ENOMEM;
        uint64_t cpu = clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID), worst = 0;
        for (; !error && n < N; n++) {
            CVPixelBufferRef b = NULL;
            if ((error = take(source, f, pool, &stamp, &b))) break;
            const uint64_t age = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - stamp.host_ns;
            if (age > worst) worst = age;
            if (!n) first = stamp;
            CVPixelBufferRelease(b);
        }
        cpu = clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID) - cpu;
        if (source->state) source->close(source);
        CVPixelBufferPoolRelease(pool);
        const uint64_t lost = n ? stamp.number - first.number + 1 - n : 0;
        /* The timers of a background shell are up to 75 ms late, so late and lost pictures are only shown here. */
        printf("%4ux%-4u %s  %d pictures, %llu lost, %.2f ms CPU each, ready at most %.2f ms late, error %d\n", f->w, f->h, word_of(f->pixels), n, lost, n ? cpu / 1e6 / n : 0, worst / 1e6, error);
        bad |= error != 0;
    }
    return bad;
}

/* What a picture of a sensor costs: the conversion alone, on noise. fine: with the noise reduction, where the format has it.
 * Not 0: a format takes longer than the time between two pictures. */
static int bench_develop(unsigned camera, bool fine)
{
    int bad = 0;
    const struct pong_camera *const c = &pong_cameras[camera];
    const size_t bytes = c->usual.stride * c->usual.height;
    uint8_t *data = malloc(bytes);
    arc4random_buf(data, bytes);
    const struct pong_raw raw = { data, .blue_first = camera == PONG_BACK, .red = 1.9f, .blue = 1.6f, .black = c->black, .matrix = c->matrix, .gain = fine ? 128 : 32 };
    for (const struct format *f = kFormats[camera]; f < kFormats[camera] + FORMATS; f++) @autoreleasepool {
        const size_t stride = f->pixels == PONG_BGRA ? 4 * f->w : f->w;
        uint8_t *out = malloc(stride * f->h * 3 / 2);
        struct pong_develop *d = NULL;
        double best = 1e9, sum = 1e9;
        uint64_t cpu = 0;
        int e = pong_develop_open(&d, c->usual, f->pixels, f->w, f->h, c->turn);
        if (!e && fine && !pong_develop_fine(d)) { pong_develop_close(d), free(out); continue; }
        for (int n = 0; !e && n < 30; n++) {
            if (n == 1) cpu = clock_gettime_nsec_np(CLOCK_PROCESS_CPUTIME_ID);  /* the first one makes its memory */
            const uint64_t t = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
            pong_develop(d, &raw, &(struct pong_picture){ f->pixels, f->w, f->h, { out, out + stride * f->h }, { stride, stride } });
            const double ms = (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t) / 1e6;
            best = MIN(best, ms), sum = n ? sum + ms : ms;
        }
        printf("%-5s %td %4ux%-4u %s  %s: %.2f ms, %.2f on average, %.2f of all cores\n", c->word, f - kFormats[camera], f->w, f->h, word_of(f->pixels),
               fine ? "with less noise" : "conversion of a sensor picture", best, sum / 30, (clock_gettime_nsec_np(CLOCK_PROCESS_CPUTIME_ID) - cpu) / 29e6);
        bad |= sum / 30 > 1000. / FPS;
        pong_develop_close(d);
        free(out);
    }
    free(data);
    return bad;
}

/* The sensor without CoreMediaIO, a line each second. */
static int look_at_sensor(unsigned camera, int seconds, NSUInteger number)
{
    if (number >= FORMATS || seconds < 1) return 2;
    struct pong_frame_source *const source = pong_sensor_source(camera, pong_pattern_source());
    const struct format *const f = &kFormats[camera][number];
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    CVPixelBufferPoolRef pool = pool_of(f);
    const uint64_t start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    int error = source->open(source, f->pixels, f->w, f->h, FPS), n = 0, all = 0;
    uint64_t line = start, lost = 0, expected = 0;
    double most_read = 0, sum = 0;
    printf("%s, %ux%u %s, turned by %u: open %d after %.0f ms\n", pong_cameras[camera].name, f->w, f->h, word_of(f->pixels), pong_cameras[camera].turn, error,
           (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - start) / 1e6);
    while (!error && clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - start < seconds * NSEC_PER_SEC) @autoreleasepool {
        struct pong_stamp stamp;
        CVPixelBufferRef b = NULL;
        const int e = take(source, f, pool, &stamp, &b);
        const uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        const struct pong_sensor_info i = pong_sensor_info(source);
        if (e && e != ETIMEDOUT) error = e;
        if (!e) {
            if (!all++) printf("first picture after %.0f ms, %.1f ms old\n", (now - start) / 1e6, (now - stamp.host_ns) / 1e6);
            n++, lost += stamp.number - expected, expected = stamp.number + 1, sum += i.develop_ms, most_read = MAX(most_read, i.read_ms);
            CVPixelBufferRelease(b);
        }
        if (now - line < NSEC_PER_SEC) continue;
        printf("%2d pictures, %llu lost so far, conversion %.2f ms%s, longest wait %.0f ms | %u lines, gain %.2f, %+.2f stops, red %.2f blue %.2f%s%s\n", n, lost,
               n ? sum / n : 0, i.fine ? " with less noise" : "", most_read, i.exposure, i.gain / 32., i.ev, i.red, i.blue, i.error ? " | TEST PATTERN: " : "", i.error ? strerror(i.error) : "");
        n = 0, sum = most_read = 0, line = now;
    }
    const int why = pong_sensor_info(source).error;
    const uint64_t t = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (!error) source->close(source);
    printf("closed in %.0f ms: %s\n", (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t) / 1e6, error ? strerror(error) : why ? strerror(why) : all ? "OK" : "no picture");
    CVPixelBufferPoolRelease(pool);
    return error || why || !all;
}

static CMIOExtensionProvider *provider_of(NSError **error)
{
    /* These never change: apps remember a camera by them. The back's are those of the time when it was alone and called "Phone Camera". */
    static NSString *const ids[PONG_CAMERAS][2] = {
        [PONG_BACK] = { @"6C9D3C9E-2B0F-4E0B-9D53-5E0B7B1D4A61", @"0F4C7B52-7F0A-4C55-8C3A-9A1E62C7D0B4" },
        [PONG_FRONT] = { @"C2A1F0D4-93B7-4A6E-8E15-7D2B6F4C9A02", @"5B8E7C13-6D2F-4F0A-A7C9-1E34D8B0F6A5" },
        [PONG_MAIN] = { @"C242F032-8735-407B-83B0-54B6E71658CB", @"F6DFF2B0-A289-400D-8789-05F2FFAB28BF" } };
    PongProvider *providerSource = [PongProvider new];
    NSMutableArray *keep = [NSMutableArray arrayWithObject:providerSource];
    CMIOExtensionProvider *provider = [CMIOExtensionProvider providerWithSource:providerSource
        clientQueue:dispatch_queue_create("org.unixnu.pong.camera.clients", NULL)];
    /* The front one first: it is the one that apps should take. */
    static const unsigned order[PONG_CAMERAS] = { PONG_FRONT, PONG_BACK, PONG_MAIN };
    for (int i = 0; i < PONG_CAMERAS; i++) {
        const unsigned camera = order[i];
        NSString *name = @(pong_cameras[camera].name);
        PongStream *pictures = [[PongStream alloc] initWithSource:pong_sensor_source(camera, pong_pattern_source()) formats:kFormats[camera]];
        PongDevice *deviceSource = [[PongDevice alloc] initWithCamera:camera];
        CMIOExtensionStream *stream = [CMIOExtensionStream streamWithLocalizedName:name streamID:[[NSUUID alloc] initWithUUIDString:ids[camera][1]]
            direction:CMIOExtensionStreamDirectionSource clockType:CMIOExtensionStreamClockTypeHostTime source:pictures];
        pictures.stream = stream;
        CMIOExtensionDevice *device = [CMIOExtensionDevice deviceWithLocalizedName:name deviceID:[[NSUUID alloc] initWithUUIDString:ids[camera][0]]
            legacyDeviceID:nil source:deviceSource];
        [keep addObjectsFromArray:@[ pictures, deviceSource ]];
        if (![device addStream:stream error:error] || ![provider addDevice:device error:error]) return nil;
    }
    gKeep = keep;
    return provider;
}

int main(int argc, char **argv)
{
    @autoreleasepool {
        if (argc == 2 && !strcmp(argv[1], "--bench")) {
            int bad = bench(pong_pattern_source());
            for (unsigned camera = 0; camera < PONG_CAMERAS; camera++) bad |= bench_develop(camera, false) | bench_develop(camera, true);
            printf("bench %s\n", bad ? "FAILED" : "OK");
            return bad;
        }
        if (argc > 2 && !strcmp(argv[1], "--sensor")) {
            unsigned camera = PONG_BACK;
            if (argc > 4) for (camera = 0; camera < PONG_CAMERAS && strcmp(argv[4], pong_cameras[camera].word); camera++);
            return camera < PONG_CAMERAS ? look_at_sensor(camera, atoi(argv[2]), argc > 3 ? (NSUInteger)atoi(argv[3]) : 0) : 2;
        }
        gLog = os_log_create("org.unixnu.pong.camera", "extension");
        NSError *error = nil;
        CMIOExtensionProvider *provider = provider_of(&error);
        if (!provider) return os_log_error(gLog, "%{public}@", error), 1;
        [CMIOExtensionProvider startServiceWithProvider:provider];
        os_log(gLog, "service up, front, back and main camera");
        CFRunLoopRun();
    }
    return 0;
}
