// Apple's on-screen keyboard while the screen is locked, and only then. PongKeyboard is an app of the user and cannot appear
// on the lock screen, so without this nobody could type the password after a sleep.
// Runs in the user's session (LaunchAgent org.unixnu.pong-lockkeyboard). By hand: pong-lockkeyboard on | off
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <libproc.h>
#include <notify.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define KEYBOARD "/System/Library/Input Methods/Assistive Control.app/Contents/MacOS/Assistive Control"
#define UA "/System/Library/PrivateFrameworks/UniversalAccess.framework/Versions/A/Frameworks/UniversalAccessCore.framework/Versions/A/UniversalAccessCore"

// The function behind the switch in System Settings: keyboard, click by dwelling, start or stop the keyboard's process, the same for dwelling.
static void (*set)(int keyboard, int dwell, int process, int dwellProcess);
static int (*isOn)(void);

// The keyboard's process of this user, or 0.
static pid_t process(void) {
    pid_t pids[4096]; char path[PROC_PIDPATHINFO_MAXSIZE];
    int n = proc_listpids(PROC_UID_ONLY, getuid(), pids, sizeof pids) / (int)sizeof *pids;
    for (int i = 0; i < n; i++)
        if (pids[i] > 0 && proc_pidpath(pids[i], path, sizeof path) > 0 && !strcmp(path, KEYBOARD)) return pids[i];
    return 0;
}

static void apply(int on, const char *why) {
    if (!isOn() != !on || !process() != !on) set(on, 0, 1, 0);
    // It gets the message to stop but stays, so end it. macOS does not start it again while the setting is off.
    pid_t p = 0;
    for (int i = 0; !on && i < 10 && (p = process()); i++) usleep(50000);
    if (!on && p) kill(p, SIGTERM);
    char at[32]; time_t t = time(NULL);
    strftime(at, sizeof at, "%F %T", localtime(&t));
    printf("%s %s: keyboard %s\n", at, why, isOn() ? "on" : "off"); fflush(stdout);
}

static int locked(void) {
    io_registry_entry_t root = IORegistryGetRootEntry(kIOMainPortDefault);
    CFTypeRef v = IORegistryEntryCreateCFProperty(root, CFSTR("IOConsoleLocked"), NULL, 0);
    int is = v && CFGetTypeID(v) == CFBooleanGetTypeID() && CFBooleanGetValue(v);
    if (v) CFRelease(v);
    IOObjectRelease(root);
    return is;
}

int main(int argc, char **argv) {
    void *h = dlopen(UA, RTLD_NOW);
    if (h) { set = dlsym(h, "UAVirtualKeyboardSetEnabled"); isOn = dlsym(h, "UAVirtualKeyboardIsEnabled"); }
    if (!set || !isOn) { fprintf(stderr, "UniversalAccessCore: %s\n", dlerror()); return 1; }
    if (argc > 1) {
        if (strcmp(argv[1], "on") && strcmp(argv[1], "off")) { fprintf(stderr, "usage: %s [on | off]\n", argv[0]); return 2; }
        apply(!strcmp(argv[1], "on"), "by hand"); return 0;
    }
    int a, b;
    dispatch_queue_t q = dispatch_get_main_queue();
    if (notify_register_dispatch("com.apple.sessionagent.screenIsLocked", &a, q, ^(int t) { apply(1, "locked"); }) ||
        notify_register_dispatch("com.apple.sessionagent.screenIsUnlocked", &b, q, ^(int t) { apply(0, "unlocked"); })) return 1;
    apply(locked(), "start");
    dispatch_main();
}
