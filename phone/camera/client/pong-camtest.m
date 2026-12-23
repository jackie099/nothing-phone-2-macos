/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* pong-camtest: list the cameras, read pictures through AVFoundation like any app, say what came. Uses the user's camera permission
 * like any app too: macOS asks once, and without a yes there are no pictures.
 *
 *   pong-camtest --list                     cameras and formats; needs no permission
 *   pong-camtest [--camera TEXT] [--size WxH] [--format 420v|BGRA] [--every] [--seconds N] [--png FILE]
 *     --camera   part of the name or id (default: "Phone Camera", else the first camera)
 *     --every    all formats one after the other, N seconds each (default 5)
 * Exit code 0: every run got pictures, none missing or repeated. */
#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <ImageIO/ImageIO.h>
#include "../pattern.h"

static NSString *name_of(OSType t) { return [NSString stringWithFormat:@"%c%c%c%c", t >> 24, t >> 16 & 255, t >> 8 & 255, t & 255]; }
static NSString *format_name(OSType t) { return t == kCVPixelFormatType_32BGRA ? @"BGRA" : name_of(t); }
static CMVideoDimensions size_of(AVCaptureDeviceFormat *f) { return CMVideoFormatDescriptionGetDimensions(f.formatDescription); }
static OSType pixels_of(AVCaptureDeviceFormat *f) { return CMFormatDescriptionGetMediaSubType(f.formatDescription); }

static bool picture_of(CVPixelBufferRef b, struct pong_picture *p)
{
    const OSType t = CVPixelBufferGetPixelFormatType(b);
    if (t != kCVPixelFormatType_32BGRA && t != kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange) return false;
    *p = (struct pong_picture){ t == kCVPixelFormatType_32BGRA ? PONG_BGRA : PONG_420V, (uint32_t)CVPixelBufferGetWidth(b), (uint32_t)CVPixelBufferGetHeight(b), { 0 }, { 0 } };
    p->plane[0] = p->pixels == PONG_BGRA ? CVPixelBufferGetBaseAddress(b) : CVPixelBufferGetBaseAddressOfPlane(b, 0);
    p->stride[0] = p->pixels == PONG_BGRA ? CVPixelBufferGetBytesPerRow(b) : CVPixelBufferGetBytesPerRowOfPlane(b, 0);
    if (p->pixels == PONG_420V) p->plane[1] = CVPixelBufferGetBaseAddressOfPlane(b, 1), p->stride[1] = CVPixelBufferGetBytesPerRowOfPlane(b, 1);
    return true;
}

/* On the CPU, so that this program does not depend on the GPU. */
static bool save_png(CVPixelBufferRef b, NSString *path)
{
    struct pong_picture p;
    bool ok = false;
    CVPixelBufferLockBaseAddress(b, kCVPixelBufferLock_ReadOnly);
    if (picture_of(b, &p)) {
        NSMutableData *rgb = [NSMutableData dataWithLength:3ul * p.width * p.height];
        uint8_t *o = rgb.mutableBytes;
        for (uint32_t y = 0; y < p.height; y++)
            for (uint32_t x = 0; x < p.width; x++, o += 3) {
                const uint8_t *s = p.plane[0] + y * p.stride[0] + x * (p.pixels == PONG_BGRA ? 4 : 1);
                if (p.pixels == PONG_BGRA) { o[0] = s[2], o[1] = s[1], o[2] = s[0]; continue; }
                const uint8_t *c = p.plane[1] + y / 2 * p.stride[1] + (x & ~1u);
                const float l = (*s - 16) * 1.16438f, u = (c[0] - 128) * 1.13839f, v = (c[1] - 128) * 1.13839f;
                const float out[3] = { l + 1.5748f * v, l - .18732f * u - .46812f * v, l + 1.8556f * u };
                for (int i = 0; i < 3; i++) o[i] = out[i] < 0 ? 0 : out[i] > 255 ? 255 : (uint8_t)(out[i] + .5f);
            }
        CGDataProviderRef data = CGDataProviderCreateWithCFData((__bridge CFDataRef)rgb);
        CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceITUR_709);
        CGImageRef image = CGImageCreate(p.width, p.height, 8, 24, 3ul * p.width, space, (CGBitmapInfo)kCGImageAlphaNone, data, NULL, false, kCGRenderingIntentDefault);
        CGImageDestinationRef file = CGImageDestinationCreateWithURL((__bridge CFURLRef)[NSURL fileURLWithPath:path], CFSTR("public.png"), 1, NULL);
        if (file) {
            CGImageDestinationAddImage(file, image, NULL);
            ok = CGImageDestinationFinalize(file);
            CFRelease(file);
        }
        CGImageRelease(image), CGColorSpaceRelease(space), CGDataProviderRelease(data);
    }
    CVPixelBufferUnlockBaseAddress(b, kCVPixelBufferLock_ReadOnly);
    return ok;
}

@interface Counter : NSObject <AVCaptureVideoDataOutputSampleBufferDelegate>
- (bool)report:(double)seconds;
@end

@implementation Counter {
@public
    NSString *_png;
@protected
    uint64_t _count, _dropped, _gaps, _missing, _repeated, _unreadable, _numbered;
    uint32_t _first, _last;
    double _start, _end, _longest;
    NSMutableArray<NSString *> *_sample;
    NSString *_kind, *_kinds;
    CVPixelBufferRef _kept;
}
- (void)captureOutput:(AVCaptureOutput *)o didOutputSampleBuffer:(CMSampleBufferRef)s fromConnection:(AVCaptureConnection *)c
{
    CVPixelBufferRef b = CMSampleBufferGetImageBuffer(s);
    if (!b) return;
    const double at = CMTimeGetSeconds(CMSampleBufferGetPresentationTimeStamp(s));
    if (_count) {
        const double d = at - _end;
        if (d > _longest) _longest = d;
        if (d > 1.5 / 30) _gaps++;
    } else {
        _start = at;
        _sample = [NSMutableArray array];
    }
    _end = at;
    NSString *kind = [NSString stringWithFormat:@"%zux%zu %@", CVPixelBufferGetWidth(b), CVPixelBufferGetHeight(b), format_name(CVPixelBufferGetPixelFormatType(b))];
    if (![kind isEqual:_kind]) _kinds = _kind ? [_kinds stringByAppendingFormat:@" then %@", kind] : kind;
    _kind = kind;
    struct pong_picture p;
    uint32_t n = 0;
    CVPixelBufferLockBaseAddress(b, kCVPixelBufferLock_ReadOnly);
    const bool read = picture_of(b, &p) && pong_pattern_read(&p, &n);
    CVPixelBufferUnlockBaseAddress(b, kCVPixelBufferLock_ReadOnly);
    if (!read) {
        _unreadable++;
    } else {
        if (!_numbered++) _first = n;
        else if (n <= _last) _repeated++;
        else _missing += n - _last - 1;
        _last = n;
    }
    if (_sample.count < 8) [_sample addObject:read ? @(n).stringValue : @"?"];
    if (++_count == 10 && _png) _kept = CVPixelBufferRetain(b);  /* saved at the end: that takes longer than a picture */
}
- (void)captureOutput:(AVCaptureOutput *)o didDropSampleBuffer:(CMSampleBufferRef)s fromConnection:(AVCaptureConnection *)c { _dropped++; }
- (bool)report:(double)seconds
{
    printf("  %llu pictures in %.0f s, %.2f fps, %s\n", _count, seconds, _count > 1 ? (_count - 1) / (_end - _start) : 0, _kinds.UTF8String ?: "-");
    printf("  times: %llu gaps, longest step %.1f ms; %llu dropped by AVFoundation\n", _gaps, _longest * 1e3, _dropped);
    if (_numbered) printf("  numbers: %s ... %u; %llu missing, %llu repeated, %llu unreadable\n", [_sample componentsJoinedByString:@" "].UTF8String,
                          _last, _missing, _repeated, _unreadable);
    else if (_count) printf("  numbers: none, this is not the test pattern\n");
    if (_kept) printf("  picture 10: %s\n", save_png(_kept, _png) ? _png.UTF8String : "could not be saved");
    CVPixelBufferRelease(_kept);
    _kept = NULL;
    const bool good = _count > 1 && !_gaps && !_dropped && !_missing && !_repeated && (!_numbered || !_unreadable);
    printf("  %s\n", good ? "OK" : "NOT OK");
    return good;
}
@end

static void spin(double seconds) { CFRunLoopRunInMode(kCFRunLoopDefaultMode, seconds, false); }

static bool run(AVCaptureDevice *camera, AVCaptureDeviceFormat *format, double seconds, NSString *png)
{
    NSError *error = nil;
    AVCaptureSession *session = [AVCaptureSession new];
    AVCaptureDeviceInput *input = [AVCaptureDeviceInput deviceInputWithDevice:camera error:&error];
    if (!input || ![session canAddInput:input]) return printf("  cannot open: %s\n", error.localizedDescription.UTF8String ?: "input refused"), false;
    AVCaptureVideoDataOutput *output = [AVCaptureVideoDataOutput new];
    Counter *counter = [Counter new];
    counter->_png = png;
    output.videoSettings = @{};  /* as the camera delivers it */
    output.alwaysDiscardsLateVideoFrames = NO;
    [output setSampleBufferDelegate:counter queue:dispatch_queue_create("pictures", NULL)];
    [session addInput:input];
    [session addOutput:output];
    id failed = [NSNotificationCenter.defaultCenter addObserverForName:AVCaptureSessionRuntimeErrorNotification object:session queue:nil
        usingBlock:^(NSNotification *n) { printf("  session error: %s\n", [n.userInfo[AVCaptureSessionErrorKey] description].UTF8String); }];
    /* The session keeps the format only when the lock is held until it runs. */
    if (![camera lockForConfiguration:&error]) return printf("  no lock: %s\n", error.localizedDescription.UTF8String), false;
    camera.activeFormat = format;
    [session startRunning];
    [camera unlockForConfiguration];
    spin(seconds);
    [session stopRunning];
    [NSNotificationCenter.defaultCenter removeObserver:failed];
    return [counter report:seconds];
}

static bool allowed(void)
{
    const AVAuthorizationStatus now = [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeVideo];
    printf("camera permission: %s\n", (const char *[]){ "not asked yet, macOS asks now", "restricted", "denied", "given" }[now]);
    if (now != AVAuthorizationStatusNotDetermined) {
        if (now != AVAuthorizationStatusAuthorized) printf("  change it in System Settings > Privacy & Security > Camera\n");
        return now == AVAuthorizationStatusAuthorized;
    }
    __block int answer = -1;
    [AVCaptureDevice requestAccessForMediaType:AVMediaTypeVideo completionHandler:^(BOOL yes) {
        dispatch_async(dispatch_get_main_queue(), ^{ answer = yes; });
    }];
    for (int i = 0; answer < 0 && i < 240; i++) spin(.5);
    printf("  answer: %s\n", answer < 0 ? "none in 2 minutes" : answer ? "allowed" : "not allowed");
    return answer == 1;
}

int main(int argc, char **argv)
{
    @autoreleasepool {
        setvbuf(stdout, NULL, _IOLBF, 0);
        NSMutableDictionary<NSString *, NSString *> *o = [NSMutableDictionary dictionary];
        for (int i = 1; i < argc; i++) {
            NSString *k = @(argv[i]);
            const bool flag = [@[ @"--list", @"--every" ] containsObject:k];
            if (!flag && (![@[ @"--camera", @"--size", @"--format", @"--seconds", @"--png" ] containsObject:k] || i + 1 == argc))
                return fprintf(stderr, "pong-camtest [--list] [--camera TEXT] [--size WxH] [--format 420v|BGRA] [--every] [--seconds N] [--png FILE]\n"), 2;
            o[k] = flag ? @"" : @(argv[++i]);
        }
        AVCaptureDeviceDiscoverySession *found = [AVCaptureDeviceDiscoverySession discoverySessionWithDeviceTypes:@[
            AVCaptureDeviceTypeBuiltInWideAngleCamera, AVCaptureDeviceTypeExternal ] mediaType:AVMediaTypeVideo position:AVCaptureDevicePositionUnspecified];
        /* The extension is started by the first program that looks for cameras. */
        for (int i = 0; !found.devices.count && i < 20; i++) spin(.5);
        printf("%lu cameras\n", found.devices.count);
        AVCaptureDevice *camera = nil;
        NSString *text = o[@"--camera"] ?: @"Phone Camera";
        for (AVCaptureDevice *d in found.devices) {
            printf("%s | %s | model %s | %s\n", d.localizedName.UTF8String, d.uniqueID.UTF8String, d.modelID.UTF8String, name_of((OSType)d.transportType).UTF8String);
            for (AVCaptureDeviceFormat *f in d.formats)
                printf("  %c %dx%d %s %.2f fps\n", [f isEqual:d.activeFormat] ? '*' : ' ', size_of(f).width, size_of(f).height,
                       format_name(pixels_of(f)).UTF8String, f.videoSupportedFrameRateRanges.firstObject.maxFrameRate);
            if (!camera && ([d.localizedName localizedCaseInsensitiveContainsString:text] || [d.uniqueID isEqual:text])) camera = d;
        }
        if (o[@"--list"]) return found.devices.count ? 0 : 1;
        if (!camera && !o[@"--camera"]) camera = found.devices.firstObject;
        if (!camera) return printf("no camera\n"), 1;
        if (!allowed()) return 1;
        const double seconds = o[@"--seconds"] ? o[@"--seconds"].doubleValue : 5;
        int runs = 0, bad = 0;
        for (AVCaptureDeviceFormat *f in camera.formats) {
            NSString *size = [NSString stringWithFormat:@"%dx%d", size_of(f).width, size_of(f).height], *pixels = format_name(pixels_of(f));
            if (o[@"--size"] && ![o[@"--size"] isEqual:size]) continue;
            if (o[@"--format"] && ![o[@"--format"] isEqual:pixels]) continue;
            if (runs && !o[@"--every"]) break;
            printf("%s: %s %s\n", camera.localizedName.UTF8String, size.UTF8String, pixels.UTF8String);
            NSString *png = o[@"--png"];
            if (png && o[@"--every"]) png = [[png stringByDeletingPathExtension] stringByAppendingFormat:@"-%@-%@.png", size, pixels];
            runs++, bad += !run(camera, f, seconds, png);
        }
        if (!runs) return printf("the camera has no such format\n"), 1;
        printf("%d of %d runs OK\n", runs - bad, runs);
        return bad != 0;
    }
}
