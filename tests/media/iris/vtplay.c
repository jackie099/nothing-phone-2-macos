// SPDX-License-Identifier: BSD-2-Clause-Patent
// Plays the test clips (.piv, notes/next/iris/tools/make_clip.py) through VideoToolbox, as an app would, and compares every picture with the CRC-32
// that ffmpeg's software decoder gave. It knows nothing about our driver, so it runs on any Mac.
//   vtplay [options] CLIP...      one after the other; ends with 0 only if every picture was right and no frame got lost
//     -s        software decoder only (the comparison)      -h   hardware or nothing
//     -w        synchronous: waits for each picture         -2   all clips at the same time, one thread each
//     -l N      N times over in the same session (each time a jump back to the start)
//     -j        jumps to the start in the middle of the clip, without waiting for what is under way
//     -n N      N sessions, one after the other, with a few frames each
//     -d SEED   damages every fifth unit, and plays the clip once more undamaged: nothing may hang, the second time must be right
//     -z        all clips in one session, with their parameter sets in the stream: the size changes on the way (same codec only).
//               Apple's own decoders refuse the other sizes (-12909): apps make a new session
//     -r FPS    at this rate instead of as fast as possible
#include <CoreMedia/CoreMedia.h>
#include <VideoToolbox/VideoToolbox.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

struct clip {
    const char *name;
    uint32_t codec,width,height,ten,units,frames;
    const struct {uint32_t at,bytes;} *unit;
    const uint32_t *crc;
    const uint8_t *data;
    uint32_t bytes;
};
struct play {                            // one session
    VTDecompressionSessionRef session;
    CMFormatDescriptionRef format;
    pthread_mutex_t lock;
    const struct clip *clip;             // whose pictures are expected now
    uint32_t *seen; uint32_t given,back,right,wrong,dropped,errors,twice; OSStatus error;
    bool checking;
    double first,last;
};
static bool software,hardware,synchronous,together,jumping,in_stream; static unsigned loops=1,sessions,damage; static double rate;
static atomic_uint under_way;

static double now(void) {return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW)/1e9;}
static uint32_t le(const uint8_t *p) {uint32_t v;memcpy(&v,p,4);return v;}
static bool load(const char *name,struct clip *c)
{
    FILE *f=fopen(name,"rb");
    if (!f) {perror(name);return false;}
    fseek(f,0,SEEK_END);
    const long n=ftell(f);
    rewind(f);
    uint8_t *b=malloc((size_t)n);
    const bool read=n>=32 && fread(b,1,(size_t)n,f)==(size_t)n;
    fclose(f);
    if (!read || le(b)!=0x31564950 || le(b+4)!=(uint32_t)n) {printf("%s: not a clip\n",name);return false;}
    const char *slash=strrchr(name,'/');
    *c=(struct clip){.name=slash ? slash+1 : name,.codec=le(b+8),.width=le(b+12),.height=le(b+16),.ten=le(b+20),.units=le(b+24),.frames=le(b+28),.data=b,.bytes=(uint32_t)n};
    c->unit=(const void *)(b+32);
    c->crc=(const uint32_t *)(const void *)(b+32+8*(size_t)c->units);
    if (c->codec>2 || c->units>100000 || c->frames>100000 || 32+8*(uint64_t)c->units+4*(uint64_t)c->frames>(uint64_t)n) return false;
    for (uint32_t i=0;i<c->units;i++) if ((uint64_t)c->unit[i].at+c->unit[i].bytes>(uint64_t)n) return false;
    return true;
}

// ---- Units as a file has them: lengths instead of start codes, parameter sets in the format ----
struct nal {const uint8_t *p; size_t n;};
static unsigned nals(const uint8_t *p,size_t n,struct nal *out,unsigned most)
{
    unsigned count=0;
    size_t i=0,from=0;
    bool open=false;
    for (;i+3<=n;) {
        if (p[i] || p[i+1] || p[i+2]!=1) {i++;continue;}
        if (open && count<most) {size_t end=i;while (end>from && !p[end-1]) end--;out[count++]=(struct nal){p+from,end-from};}
        i+=3;
        from=i;
        open=true;
    }
    if (open && count<most) out[count++]=(struct nal){p+from,n-from};
    return count;
}
static unsigned kind_of(const struct clip *c,const struct nal *n) {return c->codec ? n->p[0]>>1&63 : n->p[0]&31;}
static bool is_set(const struct clip *c,unsigned k) {return c->codec ? k>=32 && k<=34 : k==7 || k==8;}
static bool is_marker(const struct clip *c,unsigned k) {return c->codec ? k==35 : k==9;}
static bool is_sync(const struct clip *c,uint32_t unit)
{
    struct nal n[64];
    const uint8_t *p=c->data+c->unit[unit].at;
    if (c->codec==2) return c->unit[unit].bytes && !(p[0]&4) && !(p[0]&8);      // profiles 0 and 2: show_existing 0, a key frame
    const unsigned count=nals(p,c->unit[unit].bytes,n,64);
    for (unsigned i=0;i<count;i++) {const unsigned k=kind_of(c,&n[i]);if (c->codec ? k>=16 && k<=21 : k==5) return true;}
    return false;
}
// HEVC: pictures shown before a sync picture and made from what was before it. After a jump to there nobody can decode them.
static uint32_t orphans(const struct clip *c,uint32_t sync)
{
    uint32_t count=0;
    for (uint32_t u=sync+1;c->codec==1 && u<c->units && !is_sync(c,u);u++) {
        struct nal n[64];
        const unsigned parts=nals(c->data+c->unit[u].at,c->unit[u].bytes,n,64);
        for (unsigned i=0;i<parts;i++) {const unsigned k=kind_of(c,&n[i]);if (k<32) {count+=k==8 || k==9;break;}}
    }
    return count;
}
static CMFormatDescriptionRef format_of(const struct clip *c)
{
    CMFormatDescriptionRef f=NULL;
    if (c->codec==2) {
        const uint8_t box[]={1,0,0,0,c->ten ? 2 : 0,40,c->ten ? 0xa2 : 0x82,1,1,1,0,0};
        CFDataRef d=CFDataCreate(NULL,box,sizeof box);
        CFDictionaryRef atoms=CFDictionaryCreate(NULL,(const void *[]){CFSTR("vpcC")},(const void *[]){d},1,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
        CFDictionaryRef all=CFDictionaryCreate(NULL,(const void *[]){kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms},(const void *[]){atoms},1,
            &kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
        CMVideoFormatDescriptionCreate(NULL,kCMVideoCodecType_VP9,(int32_t)c->width,(int32_t)c->height,all,&f);
        CFRelease(d);CFRelease(atoms);CFRelease(all);
        return f;
    }
    struct nal n[64],sets[16];
    const uint8_t *p[16];
    size_t bytes[16];
    unsigned count=nals(c->data+c->unit[0].at,c->unit[0].bytes,n,64),k=0;
    for (unsigned i=0;i<count && k<16;i++) if (is_set(c,kind_of(c,&n[i]))) {sets[k]=n[i];p[k]=sets[k].p;bytes[k]=sets[k].n;k++;}
    const OSStatus e=c->codec ? CMVideoFormatDescriptionCreateFromHEVCParameterSets(NULL,k,p,bytes,4,NULL,&f) : CMVideoFormatDescriptionCreateFromH264ParameterSets(NULL,k,p,bytes,4,&f);
    if (e) printf("%s: format %d\n",c->name,(int)e);
    return f;
}
static CMSampleBufferRef sample_of(const struct clip *c,uint32_t unit,CMFormatDescriptionRef format,int64_t time,unsigned harm)
{
    const uint8_t *from=c->data+c->unit[unit].at;
    const uint32_t n=c->unit[unit].bytes;
    uint8_t *b=malloc(n*2+64);
    size_t bytes=0;
    if (c->codec==2) {memcpy(b,from,n);bytes=n;}
    else {
        struct nal parts[64];
        const unsigned count=nals(from,n,parts,64);
        for (unsigned i=0;i<count;i++) {
            const unsigned k=kind_of(c,&parts[i]);
            if (is_marker(c,k) || (is_set(c,k) && !in_stream)) continue;
            const uint32_t size=CFSwapInt32HostToBig((uint32_t)parts[i].n);
            memcpy(b+bytes,&size,4);
            memcpy(b+bytes+4,parts[i].p,parts[i].n);
            bytes+=4+parts[i].n;
        }
    }
    if (harm) {
        unsigned seed=harm;
        for (int i=0;i<4;i++) b[(size_t)rand_r(&seed)%bytes]^=(uint8_t)(1+rand_r(&seed)%255);
        if (rand_r(&seed)%3==0) bytes=(size_t)rand_r(&seed)%bytes+1;
    }
    CMBlockBufferRef block=NULL;
    CMSampleBufferRef s=NULL;
    CMBlockBufferCreateWithMemoryBlock(NULL,b,bytes,kCFAllocatorMalloc,NULL,0,bytes,0,&block);
    const CMSampleTimingInfo t={CMTimeMake(1,30),CMTimeMake(time,30),kCMTimeInvalid};
    CMSampleBufferCreateReady(NULL,block,format,1,1,&t,1,&bytes,&s);
    CFRelease(block);
    return s;
}

// ---- Pictures ----
static uint32_t crc_of(CVImageBufferRef image)
{
    uLong v=crc32(0,NULL,0);
    CVPixelBufferLockBaseAddress(image,kCVPixelBufferLock_ReadOnly);
    const OSType f=CVPixelBufferGetPixelFormatType(image);
    const size_t deep=f==kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange || f==kCVPixelFormatType_420YpCbCr10BiPlanarFullRange ? 2 : 1;
    for (size_t p=0;p<2;p++) {
        const uint8_t *at=CVPixelBufferGetBaseAddressOfPlane(image,p);
        const size_t stride=CVPixelBufferGetBytesPerRowOfPlane(image,p),rows=CVPixelBufferGetHeightOfPlane(image,p),across=CVPixelBufferGetWidthOfPlane(image,p)*deep*(p+1);
        for (size_t y=0;at && y<rows;y++) v=crc32(v,at+y*stride,(uInt)across);
    }
    CVPixelBufferUnlockBaseAddress(image,kCVPixelBufferLock_ReadOnly);
    return (uint32_t)v;
}
static void came(void *context,void *frame,OSStatus status,VTDecodeInfoFlags info,CVImageBufferRef image,CMTime time,CMTime duration)
{
    (void)duration;(void)time;
    struct play *p=context;
    const struct clip *c=frame;
    const uint32_t crc=image && c ? crc_of(image) : 0;
    pthread_mutex_lock(&p->lock);
    p->back++;
    p->last=now();
    if (!p->first) p->first=p->last;
    if (status) {p->errors++;p->error=status;}
    else if (!image || (info&kVTDecodeInfo_FrameDropped)) p->dropped++;
    else {
        uint32_t i=0;
        while (i<c->frames && (c->crc[i]!=crc || (p->seen && p->seen[i] && c==p->clip))) i++;
        if (i<c->frames) {p->right++;if (p->seen && c==p->clip) p->seen[i]++;}
        else p->wrong++;
    }
    pthread_mutex_unlock(&p->lock);
    atomic_fetch_sub(&under_way,1);
}
static bool open_session(struct play *p,const struct clip *c)
{
    const void *keys[3]={kCVPixelBufferPixelFormatTypeKey,kCVPixelBufferIOSurfacePropertiesKey},*values[3];
    const int32_t pixels=c->ten ? kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
    CFNumberRef number=CFNumberCreate(NULL,kCFNumberSInt32Type,&pixels);
    CFDictionaryRef none=CFDictionaryCreate(NULL,NULL,NULL,0,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
    values[0]=number;values[1]=none;
    CFDictionaryRef want=CFDictionaryCreate(NULL,keys,values,2,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
    const void *k=hardware ? kVTVideoDecoderSpecification_RequireHardwareAcceleratedVideoDecoder : kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder;
    const void *v=software ? kCFBooleanFalse : kCFBooleanTrue;
    CFDictionaryRef which=CFDictionaryCreate(NULL,&k,&v,1,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
    const VTDecompressionOutputCallbackRecord call={came,p};
    if (!p->format) p->format=format_of(c);
    const double from=now();
    const OSStatus e=p->format ? VTDecompressionSessionCreate(NULL,p->format,which,want,&call,&p->session) : -1;
    const double took=now()-from;
    CFRelease(number);CFRelease(none);CFRelease(want);CFRelease(which);
    if (e) {printf("%s: no session: %d\n",c->name,(int)e);return false;}
    CFTypeRef hard=NULL;
    VTSessionCopyProperty(p->session,kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder,NULL,&hard);
    if (!sessions) printf("%s: session in %.1f ms, %s decoder\n",c->name,took*1000,hard==kCFBooleanTrue ? "HARDWARE" : "software");
    if (hard) CFRelease(hard);
    return true;
}
static void close_session(struct play *p)
{
    if (p->session) {VTDecompressionSessionInvalidate(p->session);CFRelease(p->session);}
    if (p->format) CFRelease(p->format);
    p->session=NULL;
    p->format=NULL;
}
static void feed(struct play *p,const struct clip *c,uint32_t from,uint32_t to,unsigned harm)
{
    double due=now();
    for (uint32_t i=from;i<to;i++) {
        const bool hurt=harm && i%5==3;
        CMSampleBufferRef s=sample_of(c,i,p->format,(int64_t)p->given,hurt ? harm+i : 0);
        VTDecodeInfoFlags info=0;
        if (rate>0) {due+=1/rate;const double wait=due-now();if (wait>0) usleep((useconds_t)(wait*1e6));}
        atomic_fetch_add(&under_way,1);
        const OSStatus e=VTDecompressionSessionDecodeFrame(p->session,s,synchronous ? 0 : kVTDecodeFrame_EnableAsynchronousDecompression,(void *)(uintptr_t)c,&info);
        CFRelease(s);
        pthread_mutex_lock(&p->lock);
        p->given++;
        if (e) {p->error=e;}                            // whether the callback comes as well is up to the decoder: see `lost` below
        pthread_mutex_unlock(&p->lock);
    }
}
static bool settle(struct play *p,const char *what,uint32_t want,uint32_t missing)      // missing: how many may stay away, but not be wrong
{
    VTDecompressionSessionFinishDelayedFrames(p->session);
    const OSStatus e=VTDecompressionSessionWaitForAsynchronousFrames(p->session);
    pthread_mutex_lock(&p->lock);
    const bool good=!e && !p->wrong && p->right<=want && p->right+missing>=want && p->errors+p->dropped<=missing;
    printf("%s: %s: %u of %u pictures right, %u wrong, %u dropped, %u errors",p->clip->name,what,p->right,want,p->wrong,p->dropped,p->errors);
    if (p->error || e) printf(" (%d)",(int)(p->error ? p->error : e));
    if (p->back<p->given) printf(", %u units without an answer",p->given-p->back);
    printf("%s\n",good ? "" : "   <-- NOT as expected");
    pthread_mutex_unlock(&p->lock);
    return good;
}
static void again(struct play *p,const struct clip *c)
{
    pthread_mutex_lock(&p->lock);
    p->clip=c;
    free(p->seen);
    p->seen=calloc(c->frames,4);
    p->given=p->back=p->right=p->wrong=p->dropped=p->errors=0;
    p->error=0;
    p->first=p->last=0;
    pthread_mutex_unlock(&p->lock);
}
static bool run(const struct clip *c)
{
    struct play p={.lock=PTHREAD_MUTEX_INITIALIZER};
    bool good=true;
    again(&p,c);
    if (sessions) {
        const double from=now();
        for (unsigned i=0;i<sessions && good;i++) {
            if (!open_session(&p,c)) good=false;
            else {feed(&p,c,0,c->units<5 ? c->units : 5,0);if (i%3) VTDecompressionSessionWaitForAsynchronousFrames(p.session);}
            close_session(&p);                          // two of three wait for their pictures, the others are cut off
            free(p.seen);p.seen=calloc(c->frames,4);
        }
        printf("%s: %u sessions in %.0f ms, %u pictures right, %u wrong, %u errors\n",c->name,sessions,(now()-from)*1000,p.right,p.wrong,p.errors);
        good&=!p.wrong && !p.errors;
        free(p.seen);
        return good;
    }
    if (!open_session(&p,c)) return false;
    if (damage) {
        feed(&p,c,0,c->units,damage);
        VTDecompressionSessionFinishDelayedFrames(p.session);
        VTDecompressionSessionWaitForAsynchronousFrames(p.session);
        printf("%s: damaged: %u units given, %u answers: %u right, %u other, %u dropped, %u errors (last %d)\n",c->name,p.given,p.back,p.right,p.wrong,p.dropped,p.errors,(int)p.error);
        const OSStatus broken=p.error;
        again(&p,c);
        feed(&p,c,0,c->units,0);
        VTDecompressionSessionFinishDelayedFrames(p.session);
        VTDecompressionSessionWaitForAsynchronousFrames(p.session);
        if (p.right!=c->frames && (broken || p.error)) {  // a session may end with an error: an app makes a new one
            printf("%s: the session ended (%d), a new one\n",c->name,(int)p.error);
            close_session(&p);
            again(&p,c);
            if (!open_session(&p,c)) return false;
            feed(&p,c,0,c->units,0);
        }
        good=settle(&p,"undamaged after that",c->frames,0);
    } else for (unsigned i=0;i<loops && good;i++) {
        const double from=now();
        again(&p,c);
        if (jumping) {                                  // the frames of the first part come back once more
            uint32_t half=c->units/2,missing=0;
            feed(&p,c,0,half,0);
            pthread_mutex_lock(&p.lock);
            free(p.seen);
            p.seen=NULL;                                // so each may come twice
            pthread_mutex_unlock(&p.lock);
            feed(&p,c,0,c->units,0);
            for (uint32_t u=c->units;u-->1;) if (is_sync(c,u)) {feed(&p,c,u,c->units,0);half+=c->units-u;missing=orphans(c,u);break;}
            good=settle(&p,"jumps",c->frames+half,missing);
        } else {
            feed(&p,c,0,c->units,0);
            good=settle(&p,synchronous ? "synchronous" : "plays",c->frames,0);
        }
        const double all=now()-from;
        printf("%s: %.0f ms, %.0f pictures a second with checking, the first after %.1f ms\n",c->name,all*1000,p.right/all,(p.first-from)*1000);
    }
    close_session(&p);
    free(p.seen);
    return good;
}
static bool run_sizes(const struct clip *c,unsigned n)
{
    struct play p={.lock=PTHREAD_MUTEX_INITIALIZER};
    bool good=true;
    in_stream=true;
    again(&p,c);
    if (!open_session(&p,c)) return false;
    for (unsigned i=0;i<2*n;i++) {
        if (c[i%n].codec!=c->codec || c[i%n].ten!=c->ten) continue;
        again(&p,&c[i%n]);
        feed(&p,&c[i%n],0,c[i%n].units,0);
        good&=settle(&p,"in one session",c[i%n].frames,0);
    }
    close_session(&p);
    return good;
}
static void *thread(void *c) {return run(c) ? NULL : (void *)1;}
static void *watch(void *none)          // nothing may hang
{
    (void)none;
    unsigned still=0,before=~0u;
    for (;;) {
        sleep(1);
        const unsigned n=atomic_load(&under_way);
        still=n && n==before ? still+1 : 0;
        before=n;
        if (still>=20) {printf("HANG: %u frames without an answer for 20 s\n",n);fflush(stdout);_exit(3);}
    }
}
int main(int argc,char **argv)
{
    int o;
    while ((o=getopt(argc,argv,"shw2l:jn:d:zr:"))>=0) switch (o) {
    case 's': software=true;break;
    case 'h': hardware=true;break;
    case 'w': synchronous=true;break;
    case '2': together=true;break;
    case 'l': loops=(unsigned)atoi(optarg);break;
    case 'j': jumping=true;break;
    case 'n': sessions=(unsigned)atoi(optarg);break;
    case 'd': damage=(unsigned)atoi(optarg);break;
    case 'z': in_stream=true;break;
    case 'r': rate=atof(optarg);break;
    default: printf("usage: vtplay [-s|-h] [-w] [-2] [-l N] [-j] [-n N] [-d SEED] [-z] [-r FPS] CLIP...\n");return 2;
    }
    const unsigned n=(unsigned)(argc-optind);
    struct clip *c=calloc(n+1,sizeof *c);
    if (!n) {printf("no clip\n");return 2;}
    setvbuf(stdout,NULL,_IOLBF,0);
    for (unsigned i=0;i<n;i++) if (!load(argv[optind+(int)i],&c[i])) return 2;
    VTRegisterSupplementalVideoDecoderIfAvailable(kCMVideoCodecType_VP9);
    pthread_t w,*t=calloc(n,sizeof *t);
    pthread_create(&w,NULL,watch,NULL);
    bool good=true;
    if (in_stream) good=run_sizes(c,n);
    else if (together) {
        for (unsigned i=0;i<n;i++) pthread_create(&t[i],NULL,thread,&c[i]);
        for (unsigned i=0;i<n;i++) {void *bad=NULL;pthread_join(t[i],&bad);good&=!bad;}
    } else for (unsigned i=0;i<n;i++) good&=run(&c[i]);
    printf("%s\n",good ? "ALL RIGHT" : "NOT ALL RIGHT");
    return !good;
}
