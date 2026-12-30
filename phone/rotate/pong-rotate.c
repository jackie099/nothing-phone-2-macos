// Turns the desktop. Build: clang -arch arm64 -O2 -Wall -Wextra -framework CoreGraphics -framework CoreFoundation -framework IOKit
// pong-rotate.c -o pong-rotate && codesign -s - --force --identifier local.pong.rotate --timestamp=none pong-rotate
// Installed as /usr/local/bin/pong-rotate. 26C5035r. Public SDK build. The SkyLight calls are private SPI.
// No linking to private SDKs, registry writes, HID injection or plist edits.
#include <CoreGraphics/CoreGraphics.h>
#include <IOKit/IOKitLib.h>
#include <dlfcn.h>
#include <err.h>
#include <grp.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include "corners.h"

static io_service_t match(const char *name) {
    io_service_t s=IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(name));
    if (!s) errx(3,"no %s service",name);
    return s;
}
static CFTypeRef prop(io_service_t s, CFStringRef name) {
    return IORegistryEntryCreateCFProperty(s,name,kCFAllocatorDefault,0);
}
static bool same(io_service_t s, CFStringRef key, CFTypeRef value) {
    CFTypeRef a=prop(s,key);
    if (!a) return false;
    bool yes=CFEqual(a,value);
    CFRelease(a);
    return yes;
}
static bool hasEventService(io_service_t hid, CFStringRef uuid) {
    io_iterator_t it;
    if (IORegistryEntryCreateIterator(hid,kIOServicePlane,kIORegistryIterateRecursively,&it))
        return false;
    bool ok=false;
    io_service_t child;
    while (!ok && (child=IOIteratorNext(it))) {
        ok=IOObjectConformsTo(child,"IOHIDEventService") &&
           same(child,CFSTR("displayUUID"),uuid);
        IOObjectRelease(child);
    }
    IOObjectRelease(it);
    return ok;
}

static void corners(io_service_t fb, unsigned angle, CGSize size) {
    io_service_t hid=match("PongDigitizer");
    CFStringRef uuid=prop(fb,CFSTR("IOMFBUUID"));
    if (!uuid || CFGetTypeID(uuid)!=CFStringGetTypeID() || CFStringGetLength(uuid)!=36 ||
        !same(hid,CFSTR("displayUUID"),uuid) || !same(hid,CFSTR("kUSBContainerID"),uuid) ||
        !same(hid,CFSTR("DisplayIntegrated"),kCFBooleanTrue) || !hasEventService(hid,uuid))
        errx(4,"check IOHIDEventService, UUID pairing and kern.pong_touch=208");
    CFDataRef r=prop(hid,CFSTR("PongPanelCornerReport"));
    if (!r || CFGetTypeID(r)!=CFDataGetTypeID() ||
        !checkCorners(CFDataGetBytePtr(r),CFDataGetLength(r),angle,size.width,size.height,true))
        errx(4,"missing or inconsistent rotate1 report, angle or desktop bounds");
    CFRelease(uuid);
    CFRelease(r);
    IOObjectRelease(hid);
    puts("PASS UUID pairing, synthetic HID report and geometry model (no taps sent)");
}

// Root may be in cron's bootstrap namespace. Enter the console user's GUI
// domain, then drop root and re-exec before initializing any display API.
static void consoleUser(const char *op, bool joined) {
    struct stat st;
    if (stat("/dev/console",&st) || st.st_uid<501) errx(3,"no logged-in desktop");
    if (geteuid()!=0) {
        if (st.st_uid!=geteuid()) errx(3,"run as the console user or root");
        return;
    }
    struct passwd *pw=getpwuid(st.st_uid);
    if (!pw) errx(3,"unknown console user");
    char exe[PATH_MAX], uid[24];
    uint32_t n=sizeof exe;
    if (_NSGetExecutablePath(exe,&n) || exe[0]!='/') errx(3,"use an absolute path");
    snprintf(uid,sizeof uid,"%u",st.st_uid);
    if (!joined) {
        execl("/bin/launchctl","launchctl","asuser",uid,exe,"--joined",op,(char*)NULL);
        err(3,"launchctl asuser");
    }
    char *name=strdup(pw->pw_name), *home=strdup(pw->pw_dir);
    gid_t group=pw->pw_gid;
    if (!name || !home || initgroups(name,group) || setgid(group) || setuid(st.st_uid) ||
        setenv("HOME",home,1) || setenv("USER",name,1) || setenv("LOGNAME",name,1) ||
        unsetenv("CFFIXED_USER_HOME") || unsetenv("TMPDIR")) err(3,"switch to desktop user");
    execl(exe,exe,op,(char*)NULL);
    err(3,"relaunch");
}

static int angleOf(CGDirectDisplayID id) {
    double a=CGDisplayRotation(id);
    for (int i=0; i<360; i+=90)
        if (a==i || a==i-360) return i;
    return -1;
}
// Upright is taller than wide in every size that System Settings offers, 540x1206 to 800x1787.
static bool correct(int angle, CGSize s) {
    if (angle<0) return false;
    return (angle%180) ? s.width>s.height : s.width<s.height;
}
int main(int argc, char **argv) {
    alarm(30);
    bool joined=argc==3 && !strcmp(argv[1],"--joined") && geteuid()==0;
    const char *op=argc==1 ? "status" : argv[argc-1];
    int target=-1;
    const char *values[]={"0","90","180","270"};
    for (int i=0;i<4;i++) if (!strcmp(op,values[i])) target=i*90;
    if ((argc>2 && !joined) || (target<0 && strcmp(op,"status") && strcmp(op,"corners")))
        errx(2,"usage: pong-rotate [status|corners|0|90|180|270]");
    consoleUser(op,joined);
    io_service_t fb=match("NativeLegacyDisplay");
    CGDirectDisplayID id[2];
    uint32_t count=0;
    if (CGGetActiveDisplayList(2,id,&count) || count!=1 || id[0]!=CGMainDisplayID() ||
        CGDisplayIsInMirrorSet(id[0])) errx(3,"need one active, unmirrored pong desktop");
    void *sl=dlopen("/System/Library/PrivateFrameworks/SkyLight.framework/SkyLight",RTLD_LOCAL|RTLD_NOW);
    if (!sl) errx(3,"%s",dlerror());
    CFDictionaryRef (*info)(CGDirectDisplayID)=dlsym(sl,"SLSCopyDisplayInfoDictionary");
    CGError (*service)(CGDirectDisplayID,io_service_t *)=dlsym(sl,"SLSServiceForDisplayNumber");
    CGError (*rotate)(CGDirectDisplayID,int)=dlsym(sl,"SLSSetDisplayRotation");
    // Match MPDisplay's distinction between a legacy service port and
    // native CA display info. The returned port is cached by SkyLight.
    io_service_t port=IO_OBJECT_NULL;
    int legacy=(service && !service(id[0],&port)) ? (port!=IO_OBJECT_NULL) : -1;
    int bit=-1;
    if (legacy==1) {
        CFTypeRef options=prop(port,CFSTR("IOFBProbeOptions"));
        int flags=0;
        if (options && CFGetTypeID(options)==CFNumberGetTypeID() &&
            CFNumberGetValue(options,kCFNumberIntType,&flags)) bit=!!(flags&0x400);
        if (options) CFRelease(options);
    }
    CFDictionaryRef dict=info ? info(id[0]) : NULL;
    CFTypeRef support=dict ? CFDictionaryGetValue(dict,CFSTR("kCGDisplaySupportsRotation")) : NULL;
    int cap=-1;
    if (support && CFGetTypeID(support)==CFBooleanGetTypeID()) cap=CFBooleanGetValue(support);
    if (support && CFGetTypeID(support)==CFNumberGetTypeID()) CFNumberGetValue(support,kCFNumberIntType,&cap);
    if (dict) CFRelease(dict);
    int a=angleOf(id[0]);
    CGSize s=CGDisplayBounds(id[0]).size;
    printf("display=%u builtin=%d legacyPort=%d probeBit10=%d kCGDisplaySupportsRotation=%d SPI=%d layerRotationOff=%d angle=%d bounds=%.0fx%.0f\n",
        id[0],CGDisplayIsBuiltin(id[0]),legacy,bit,cap,rotate!=NULL,
        same(fb,CFSTR("SupportsRotation"),kCFBooleanFalse) &&
        same(fb,CFSTR("IOMFBSupportsRotation"),kCFBooleanFalse),a,s.width,s.height);
    fflush(stdout);
    if (target>=0 && (a!=target || !correct(a,s))) {
        if (!rotate) errx(3,"SLSSetDisplayRotation unavailable");
        CGError rc=rotate(id[0],target);
        if (rc) errx(5,"SLSSetDisplayRotation(%d) returned %d",target,rc);
        // Process display-change notifications before checking the new geometry.
        for (int i=0;i<100;i++) {
            CFRunLoopRunInMode(kCFRunLoopDefaultMode,0.05,false);
            usleep(50000);
            a=angleOf(id[0]);
            s=CGDisplayBounds(id[0]).size;
            if (a==target && correct(a,s)) break;
        }
        printf("after angle=%d bounds=%.0fx%.0f\n",a,s.width,s.height);
    }
    // Which of the two loudspeakers is on the left. Kernels from before 2026-12-31 have one loudspeaker and no such name.
    if (a>=0) sysctlbyname("kern.pong_speaker_turn",NULL,NULL,&a,sizeof a);
    if (target>=0 && target!=a) errx(6,"angle did not settle, check status");
    if (!strcmp(op,"corners")) {
        if (!correct(a,s) || s.width*s.height!=540*1206) errx(6,"corners needs the 540x1206 desktop");
        corners(fb,(unsigned)a,s);
    }
    IOObjectRelease(fb);
    return correct(a,s) ? 0 : 6;
}
