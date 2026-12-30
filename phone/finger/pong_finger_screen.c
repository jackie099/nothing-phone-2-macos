/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* See pong_finger_screen.h. The light is made by two: a small program in the desktop's session draws the ring or the disc, and the kernel
 * drives the panel at the brightness the sensor needs. The program reads one letter per change, answers with the same letter when it is
 * drawn, and leaves when our end of the pipe closes, so nothing stays on the screen when this process dies. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "pong_finger_screen.h"

#ifndef SCREEN_SYSCTL                       /* the host test has its own screen and no session to join */
#define SCREEN_SYSCTL sysctlbyname
#define SCREEN_WRITE write
#define SCREEN_JOINS 1
#endif
enum {DiscMs = 3000, FirstMs = 4000, DrawMs = 500, RestSeconds = 10};
const char *pong_finger_screen_program = "/usr/local/bin/pong-finger-screen";
static volatile sig_atomic_t gLit;
static struct {pid_t process; uid_t user; int to, from, shown; time_t rest;} s = {.to = -1, .from = -1};

int pong_finger_touch(int *x, int *y)
{
    char text[32] = "";
    size_t bytes = sizeof text - 1;
    unsigned down;
    if (SCREEN_SYSCTL("kern.pong_finger_touch", text, &bytes, NULL, 0)) return -1;
    return sscanf(text, "%u %d %d", &down, x, y) == 3 && down;
}
int pong_finger_dark(void)
{
    int dark = 1, state = 0;                /* 2 = awake; on the way up or down it is not lit yet or any more */
    size_t bytes = sizeof dark;
    if (SCREEN_SYSCTL("kern.pong_panel_dark", &dark, &bytes, NULL, 0) || dark) return 1;
    bytes = sizeof state;
    return SCREEN_SYSCTL("kern.pong_panel_state", &state, &bytes, NULL, 0) || state != 2;
}

/* ---- the drawing ---- */
static void stop(void)
{
    if (s.to >= 0) {close(s.to); close(s.from);}
    if (s.process > 0) {kill(s.process, SIGTERM); waitpid(s.process, NULL, 0);}
    s.to = s.from = -1;
    s.process = 0;
    s.shown = PongLightOff;
}
static int start(uid_t user)
{
    extern char **environ;
    char number[16], name[16];
    int in[2], out[2];
    posix_spawn_file_actions_t files;
    posix_spawnattr_t how;
    snprintf(number, sizeof number, "%u", user);
    snprintf(name, sizeof name, "#%u", user);
#ifdef SCREEN_JOINS                         /* the session's windows are only for its own user, inside it */
    char *const words[] = {"/bin/launchctl", "asuser", number, "/usr/bin/sudo", "-n", "-u", name, (char *)pong_finger_screen_program, NULL};
#else
    char *const words[] = {(char *)pong_finger_screen_program, NULL};
#endif
    if (pipe(in)) return -1;
    if (pipe(out)) {close(in[0]); close(in[1]); return -1;}
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_adddup2(&files, in[0], 0);
    posix_spawn_file_actions_adddup2(&files, out[1], 1);
    posix_spawn_file_actions_addopen(&files, 2, "/dev/null", O_WRONLY, 0);
    posix_spawnattr_init(&how);
    posix_spawnattr_setflags(&how, POSIX_SPAWN_CLOEXEC_DEFAULT);        /* it gets these three and nothing else of ours */
    const int error = posix_spawn(&s.process, words[0], &files, &how, words, environ);
    posix_spawnattr_destroy(&how);
    posix_spawn_file_actions_destroy(&files);
    close(in[0]);
    close(out[1]);
    s.to = in[1];
    s.from = out[0];
    s.user = user;
    fcntl(s.to, F_SETNOSIGPIPE, 1);
    fcntl(s.to, F_SETFD, FD_CLOEXEC);
    fcntl(s.from, F_SETFD, FD_CLOEXEC);
    if (!error) return 0;
    s.process = 0;
    stop();
    errno = error;
    return -1;
}
static int draw(int mode, int patience_ms)  /* 0 when it is on the screen */
{
    const char letter = (char)('0' + mode);
    char answer = 0;
    struct pollfd p = {s.from, POLLIN, 0};
    if (SCREEN_WRITE(s.to, &letter, 1) == 1)
        while (poll(&p, 1, patience_ms) == 1 && read(s.from, &answer, 1) == 1) if (answer == letter) {s.shown = mode; return 0;}
    stop();                                 /* it died or hangs: the next one starts afresh */
    errno = EPIPE;
    return -1;
}
static int show(int mode)
{
    if (mode == PongLightOff) return s.to < 0 || s.shown == mode ? 0 : draw(mode, DrawMs);
    struct pollfd p = {s.from, POLLIN, 0};
    struct stat console = {.st_uid = getuid()};
    bool fresh = false;
#ifdef SCREEN_JOINS
    if (stat("/dev/console", &console) || console.st_uid < 501) {stop(); errno = ENXIO; return -1;}
#endif
    if (s.to >= 0 && (console.st_uid != s.user || (poll(&p, 1, 0) == 1 && p.revents & POLLHUP))) stop();    /* another user, or it died */
    if (s.to < 0) {
        /* a program that does not work is not started again and again */
        if (access(pong_finger_screen_program, X_OK)) return -1;
        if (time(NULL) < s.rest) {errno = EPIPE; return -1;}
        s.rest = time(NULL) + RestSeconds;
        if (start(console.st_uid)) return -1;
        fresh = true;
    }
    if (s.shown == mode) return 0;
    if (draw(mode, fresh ? FirstMs : DrawMs)) return -1;
    s.rest = 0;
    return 0;
}

/* ---- the light ---- */
static int bright(int ms) {return SCREEN_SYSCTL("kern.pong_finger_light", NULL, NULL, &ms, sizeof ms);}

void pong_finger_tick(void) {int ms = 18; SCREEN_SYSCTL("kern.pong_haptic", NULL, NULL, &ms, sizeof ms);}   /* an older kernel has none */
int pong_finger_light(int mode)
{
    if (mode == PongLightDisc) {            /* first the disc, then the brightness, or the whole desktop would flash */
        if (show(mode)) return -1;
        gLit = 1;                           /* before it is lit, for a signal in between */
        if (!bright(DiscMs)) return 0;
        const int error = errno;
        pong_finger_light(PongLightOff);
        errno = error;
        return -1;
    }
    int r = 0;
    if (gLit && !(r = bright(0))) gLit = 0;
    return show(mode) ? -1 : r;
}
static void out(void) {if (gLit) bright(0);}    /* what is drawn goes away with this process */
static void die(int signal)                 /* the old action is in place again */
{
    out();
    /* a crash happens once more on return, now for the crash report; the others are sent again */
    if (signal != SIGSEGV && signal != SIGBUS && signal != SIGILL && signal != SIGFPE && signal != SIGTRAP) raise(signal);
}
void pong_finger_light_guard(void)
{
    static const int all[] = {SIGHUP, SIGINT, SIGQUIT, SIGTERM, SIGABRT, SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP};
    static int done;
    if (done++) return;
    atexit(out);
    for (unsigned i = 0; i < sizeof all / sizeof *all; i++) {
        struct sigaction old, mine = {.sa_handler = die, .sa_flags = SA_RESETHAND};
        if (!sigaction(all[i], NULL, &old) && old.sa_handler == SIG_DFL) sigaction(all[i], &mine, NULL);
    }
}
