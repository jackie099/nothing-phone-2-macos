// SPDX-License-Identifier: BSD-2-Clause-Patent
// What the finger sees, drawn over everything in the user's session, the lock screen too: a ring where to press, and while a picture is
// taken a white disc on a black screen (the sensor is behind the panel and sees the finger by that light). The fingerprint service
// starts it as the desktop's user and writes one letter per change: 0 nothing, 1 ring, 2 disc, q or end of file: leave.
// The lock screen covers every window level; what stays above it is a window server "space" of its own at a high absolute level.
#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>
#include <dlfcn.h>
#include <sys/sysctl.h>

static const CGFloat PanelW=1080,PanelH=2412,SensorX=540,SensorY=2186,Disc=93;     // panel pixels, upright

@interface Glass : NSView
@property int mode;
@end
@implementation Glass
- (BOOL)isFlipped {return YES;}
- (void)drawRect:(NSRect)dirty
{
    const NSRect b=self.bounds;
    const BOOL lying=b.size.width>b.size.height;
    const CGFloat k=(lying ? b.size.height : b.size.width)/PanelW;
    // Turned desktop: the sensor stays where it is on the panel. Which way it lies comes from the screen's rotation.
    CGFloat x=SensorX*k,y=SensorY*k;
    if (lying) {
        const double turn=CGDisplayRotation(CGMainDisplayID());
        if (turn==270) {x=SensorY*k; y=(PanelW-SensorX)*k;} else {x=(PanelH-SensorY)*k; y=SensorX*k;}
    }
    if (_mode==2) {[NSColor.blackColor set]; NSRectFill(b);} else {[NSColor.clearColor set]; NSRectFillUsingOperation(b,NSCompositingOperationCopy);}
    const CGFloat r=Disc*k;
    NSBezierPath *p=[NSBezierPath bezierPathWithOvalInRect:NSMakeRect(x-r,y-r,2*r,2*r)];
    if (_mode==2) {[NSColor.whiteColor set]; [p fill];}
    else if (_mode==1) {
        [[NSColor colorWithWhite:0 alpha:0.35] set]; [p fill];
        [[NSColor colorWithWhite:1 alpha:0.85] set]; p.lineWidth=2; [p stroke];
        NSImage *mark=[NSImage imageWithSystemSymbolName:@"touchid" accessibilityDescription:@"Touch ID"];
        mark=[mark imageWithSymbolConfiguration:[[NSImageSymbolConfiguration configurationWithPointSize:r weight:NSFontWeightRegular]
            configurationByApplyingConfiguration:[NSImageSymbolConfiguration configurationWithPaletteColors:@[NSColor.whiteColor]]]];
        const NSSize s=mark.size;
        [mark drawInRect:NSMakeRect(x-s.width/2,y-s.height/2,s.width,s.height) fromRect:NSZeroRect operation:NSCompositingOperationSourceOver
            fraction:0.9 respectFlipped:YES hints:nil];
    }
}
- (void)mouseDown:(NSEvent *)e {(void)e;}                                          // a press on the ring is for the sensor alone
@end

@interface Pane : NSPanel
@end
@implementation Pane
- (BOOL)canBecomeKeyWindow {return NO;}
- (BOOL)canBecomeMainWindow {return NO;}
@end

static Pane *pane; static Glass *glass; static int space;
static void above(NSWindow *w)
{
    void *l=dlopen("/System/Library/PrivateFrameworks/SkyLight.framework/SkyLight",RTLD_LAZY);
    int (*connection)(void)=dlsym(l,"SLSMainConnectionID");
    int (*create)(int,int,int)=dlsym(l,"SLSSpaceCreate");
    int (*level)(int,int,int)=dlsym(l,"SLSSpaceSetAbsoluteLevel");
    int (*show)(int,CFArrayRef)=dlsym(l,"SLSShowSpaces");
    int (*move)(int,int,CFArrayRef,int)=dlsym(l,"SLSSpaceAddWindowsAndRemoveFromSpaces");
    if (!connection || !create || !level || !show || !move) return;
    const int c=connection();
    if (!space) {
        space=create(c,1,0);
        level(c,space,400);                                                         // the lock screen's own space is at 300
    }
    move(c,space,(__bridge CFArrayRef)@[@(w.windowNumber)],7);
    show(c,(__bridge CFArrayRef)@[@(space)]);                                       // after the window is in it: shown empty, it stays out of sight
}
static void set(int mode)
{
    NSScreen *s=NSScreen.screens.firstObject;
    if (!mode || !s) {[pane orderOut:nil]; glass.mode=0; return;}
    if (!pane) {
        pane=[[Pane alloc] initWithContentRect:s.frame styleMask:NSWindowStyleMaskBorderless|NSWindowStyleMaskNonactivatingPanel
            backing:NSBackingStoreBuffered defer:NO];
        pane.opaque=NO; pane.backgroundColor=NSColor.clearColor; pane.hasShadow=NO; pane.level=CGShieldingWindowLevel()+1;
        pane.animationBehavior=NSWindowAnimationBehaviorNone; pane.hidesOnDeactivate=NO; pane.canHide=NO;
        pane.collectionBehavior=NSWindowCollectionBehaviorCanJoinAllSpaces|NSWindowCollectionBehaviorStationary|
            NSWindowCollectionBehaviorFullScreenAuxiliary|NSWindowCollectionBehaviorIgnoresCycle;
        pane.sharingType=NSWindowSharingReadOnly;
        glass=[[Glass alloc] initWithFrame:NSMakeRect(0,0,s.frame.size.width,s.frame.size.height)];
        pane.contentView=glass;
    }
    [pane setFrame:s.frame display:NO];
    glass.frame=NSMakeRect(0,0,s.frame.size.width,s.frame.size.height);
    glass.mode=mode; glass.needsDisplay=YES;
    [pane orderFrontRegardless];
    above(pane);
    [glass display]; [CATransaction flush];
}
int main(void)
{
    @autoreleasepool {
        [NSApplication sharedApplication];
        NSApp.activationPolicy=NSApplicationActivationPolicyAccessory;
        [NSThread detachNewThreadWithBlock:^{
            char c;
            while (read(0,&c,1)==1) {
                if (c=='q') break;
                if (c>='0' && c<='2') dispatch_sync(dispatch_get_main_queue(),^{set(c-'0');});
                if (c>='0' && c<='2') write(1,&c,1);                                // drawn and handed to the window server
            }
            exit(0);
        }];
        [NSNotificationCenter.defaultCenter addObserverForName:NSApplicationDidChangeScreenParametersNotification object:nil queue:nil
            usingBlock:^(NSNotification *n) {(void)n; if (glass.mode) set(glass.mode);}];
        [NSApp run];
    }
}
