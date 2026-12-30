// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "sensord.h"
#include "orient.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define FRAME_MAX (8 + 0x4400)
extern char **environ;
static int packets = -1, arena = -1;
static bool verbose, dry;
static const char *test;               // host tests: files instead of sysctls and devices
static const char *root = "/private/var/root/.pong-sensors", *rotate = "/usr/local/bin/pong-rotate";
static const char *state_path = "/private/var/run/pong-sensord.state";
static volatile sig_atomic_t quit;
static struct orient orient = {.angle = -1, .candidate = -1};
static unsigned mode;
static uint32_t accel_count;

uint64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}
static void line(const char *format, va_list ap)
{
    static uint64_t first;
    if (!first) first = now_ms();
    char text[1024];
    vsnprintf(text, sizeof text, format, ap);
    const uint64_t ms = now_ms() - first;
    fprintf(stderr, "%7llu.%03llu %s\n", (unsigned long long)(ms / 1000), (unsigned long long)(ms % 1000), text);
}
void note(const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    line(format, ap);
    va_end(ap);
}
void detail(const char *format, ...)
{
    if (!verbose) return;
    va_list ap;
    va_start(ap, format);
    line(format, ap);
    va_end(ap);
}

// --- sysctls ---
static bool get_text(const char *name, char *out, size_t size)
{
    memset(out, 0, size);
    if (!test) {
        size_t n = size - 1;
        return !sysctlbyname(name, out, &n, NULL, 0);
    }
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s/%s", test, name);
    const int fd = open(path, O_RDONLY);
    const ssize_t n = fd < 0 ? -1 : read(fd, out, size - 1);
    if (fd >= 0) close(fd);
    return n > 0;
}
static int get_number(const char *name)
{
    int v = -1;
    size_t n = sizeof v;
    if (!test) return sysctlbyname(name, &v, &n, NULL, 0) ? -1 : v;
    char text[32];
    return get_text(name, text, sizeof text) ? atoi(text) : -1;
}
static void publish(const char *name, const char *text)
{
    if (!test) {
        if (sysctlbyname(name, NULL, NULL, (void *)(uintptr_t)text, strlen(text))) detail("%s: %s", name, strerror(errno));
        return;
    }
    char path[PATH_MAX], temp[PATH_MAX];
    snprintf(path, sizeof path, "%s/%s", test, name);
    snprintf(temp, sizeof temp, "%s.new", path);
    FILE *f = fopen(temp, "w");
    if (!f) return;
    fputs(text, f);
    fclose(f);
    rename(temp, path);
}

static bool set_number(const char *name, int v)
{
    if (!test) return !sysctlbyname(name, NULL, NULL, &v, sizeof v);
    char text[16];
    snprintf(text, sizeof text, "%d", v);
    publish(name, text);
    return true;
}

// --- the link ---
bool send_packet(unsigned channel, const void *data, size_t length)
{
    uint8_t frame[8 + 4096] = {0};
    if (length > 4096) return false;
    put16(frame, (uint16_t)channel);
    put32(frame + 4, (uint32_t)length);
    memcpy(frame + 8, data, length);
    for (unsigned i = 0; i < 100; i++) {
        if (write(packets, frame, 8 + length) == (ssize_t)(8 + length)) return true;
        if (errno != ENOBUFS && errno != EINTR) break;
        usleep(5000);
    }
    note("link: could not send %zu bytes on channel %u: %s", length, channel, strerror(errno));
    return false;
}
bool arena_read(uint32_t at, void *to, size_t length) {return pread(arena, to, length, at) == (ssize_t)length;}
bool arena_write(uint32_t at, const void *from, size_t length) {return pwrite(arena, from, length, at) == (ssize_t)length;}

// --- turning the desktop ---
static struct {pid_t pid; uint64_t since; int angle, last, failures;} turning = {.last = -1};
static void turn(int angle)
{
    char text[8];
    snprintf(text, sizeof text, "%d", angle);
    if (dry) {note("rotate: would run %s %s", rotate, text); turning.last = angle; return;}
    char *argv[] = {(char *)(uintptr_t)rotate, text, NULL};
    const int rc = posix_spawn(&turning.pid, rotate, NULL, NULL, argv, environ);
    if (rc) {
        turning.pid = 0;
        turning.failures++;
        note("rotate: cannot run %s: %s", rotate, strerror(rc));
        return;
    }
    turning.since = now_ms();
    turning.angle = angle;
    note("rotate: %d (x=%.1f y=%.1f z=%.1f)", angle, (double)ssc_accel.v[0], (double)ssc_accel.v[1], (double)ssc_accel.v[2]);
}
static void watch_turn(void)
{
    int status;
    if (!turning.pid) return;
    const pid_t done = waitpid(turning.pid, &status, WNOHANG);
    if (!done) {
        if (now_ms() - turning.since > 40000) kill(turning.pid, SIGKILL);
        return;
    }
    if (done > 0 && WIFEXITED(status) && !WEXITSTATUS(status)) turning.last = turning.angle, turning.failures = 0;
    else {
        turning.failures++;
        orient.angle = -1;             // try again on the next steady reading
        note("rotate: %s %d failed, status 0x%x", rotate, turning.angle, status);
    }
    turning.pid = 0;
}
static void on_accel(void)
{
    static uint64_t shown;
    const uint64_t now = now_ms();
    const float *v = ssc_accel.v;
    accel_count++;
    if (now - shown >= 90) {
        char text[200];
        shown = now;
        snprintf(text, sizeof text, "x=%.2f y=%.2f z=%.2f accuracy=%u n=%u up=%d desktop=%d", (double)v[0], (double)v[1],
                 (double)v[2], ssc_accel.accuracy, accel_count, orient_read(&orient, v[0], v[1], v[2]), turning.last);
        publish("kern.pong_accel", text);
    }
    if (!(mode & MODE_ROTATE)) {orient.angle = -1; return;}
    int angle;
    // One change at a time, and a helper that keeps failing is left alone.
    if (turning.pid || turning.failures >= 3) return;
    const int lifted = orient.candidate < 0 ? -1 : get_number("kern.pong_touch_lifted");   // ms, 0 while touched; -1: an older kernel
    if (orient_feed(&orient, v[0], v[1], v[2], now, lifted >= 0 && lifted < ORIENT_LIFTED_MS, &angle)) turn(angle);
}

// --- the light, for the automatic brightness of macOS ---
// The kernel makes a sensor of macOS out of the first reading. Curve, fading and what the user prefers are macOS's own.
// The colour goes first, so that macOS gets the two together. In the dark the sensor counts too little to tell a colour: the last one stays.
static char bright_text[24] = "off";
static int kelvin(void)
{
    enum {CLEAR = 3, KELVIN = 4, ENOUGH = 20};         // the sensor's six numbers: red, green, blue, clear, kelvin, clear
    const float *v = ssc_colour.v;
    return ssc_colour.at && ssc_colour.count > KELVIN && v[CLEAR] >= ENOUGH && v[KELVIN] >= 1000 && v[KELVIN] <= 15000 ? (int)v[KELVIN] : 0;
}
static void give_colour(void)
{
    static uint64_t seen;
    static bool refused;                                // an older kernel has no kern.pong_kelvin
    const int k = kelvin();
    if (!k || refused || ssc_colour.at == seen) return;
    seen = ssc_colour.at;
    refused = !set_number("kern.pong_kelvin", k);
    if (refused) note("light for macOS: without its colour");
}
static void give_light(void)
{
    static uint64_t sent;
    const char *state = "off";
    give_colour();
    if (!(mode & MODE_BRIGHT)) sent = 0;
    else if (get_number("kern.pong_panel_state") != 2 || get_number("kern.pong_panel_dark")) state = "screen-off", sent = 0;   // the latest one again on waking
    else if (!ssc_light.at || !(ssc_light.v[0] >= 0)) state = "waiting-for-light";      // also for "not a number"
    else {
        if (ssc_light.at != sent && set_number("kern.pong_lux", (int)(fminf(ssc_light.v[0], 1e5f) * 1000))) sent = ssc_light.at;
        state = sent == ssc_light.at ? "macos" : "refused";
    }
    if (strcmp(bright_text, state)) note("light for macOS: %s", state);
    snprintf(bright_text, sizeof bright_text, "%s", state);
}

// Rotation and brightness serve the screen. While it is dark their sensors rest, and the sensor DSP with them: 15 readings a second kept the
// whole chip from its deepest state (kern.pong_soc_sleep).
static unsigned wanted(void)
{
    const bool dark = get_number("kern.pong_panel_state") == 3 || get_number("kern.pong_panel_dark") == 1;
    return dark ? mode & ~(unsigned)(MODE_ROTATE | MODE_BRIGHT) : mode;
}

// --- what survives a restart of the daemon, valid for one boot ---
struct saved {char boot[40]; unsigned client, port, node, service_port; int clean;};
static void boot_id(char *out, size_t size) {if (!get_text("kern.bootsessionuuid", out, size)) snprintf(out, size, "unknown");}
static struct saved load(void)
{
    struct saved s = {0}, none = {0};
    char boot[40];
    boot_id(boot, sizeof boot);
    FILE *f = fopen(state_path, "r");
    if (!f) return none;
    const int n = fscanf(f, "%39s %u %u %u %u %d", s.boot, &s.client, &s.port, &s.node, &s.service_port, &s.clean);
    fclose(f);
    return n == 6 && !strcmp(s.boot, boot) ? s : none;
}
static void save(const struct saved *s)
{
    char temp[PATH_MAX];
    snprintf(temp, sizeof temp, "%s.new", state_path);
    const int fd = open(temp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return;
    dprintf(fd, "%s %u %u %u %u %d\n", s->boot, s->client, s->port, s->node, s->service_port, s->clean);
    close(fd);
    rename(temp, state_path);
}
static void write_list(void)
{
    static size_t before;
    static char text[32768], path[PATH_MAX], temp[PATH_MAX];
    const size_t n = ssc_list(text, sizeof text);
    if (!n || n == before) return;
    before = n;
    snprintf(path, sizeof path, "%s/sensors.txt", root);
    snprintf(temp, sizeof temp, "%s.new", path);
    const int fd = open(temp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return;
    const bool ok = write(fd, text, n) == (ssize_t)n;
    close(fd);
    if (ok) rename(temp, path);
}
static void stop(int s) {(void)s; quit = 1;}
static void usage(void)
{
    fputs("usage: pong-sensord [-d] [-v] [-n] [-u] [-x] [-t seconds] [-r directory] [-R rotate-command]\n"
          "  -d  run in the background, log to /private/var/log/pong-sensord.log\n"
          "  -v  log every request from the DSP\n"
          "  -n  only say which rotation would run\n"
          "  -u  also turn the desktop upside down\n"
          "  -x  exchange 90 and 270\n"
          "  -t  stop after this many seconds\n"
          "What it does is set live by kern.pong_sensors_mode: 1 list, 2 accelerometer, 4 rotate, 8 light, 16 proximity,\n"
          "32 the light for the automatic brightness of macOS.\n", stderr);
    exit(2);
}
static void background(void)
{
    static const char log[] = "/private/var/log/pong-sensord.log";
    struct stat st;
    const pid_t child = fork();
    if (child < 0) exit(1);
    if (child) _exit(0);
    setsid();
    const bool large = !lstat(log, &st) && st.st_size > 1 << 20;
    const int out = open(log, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | (large ? O_TRUNC : 0), 0600), in = open("/dev/null", O_RDONLY);
    if (out < 0 || in < 0) exit(1);
    dup2(in, 0);
    dup2(out, 1);
    dup2(out, 2);
}
static bool link_up(const char *word)
{
    char text[512];
    return get_text("kern.pong_slpi_status", text, sizeof text) && strstr(text, word);
}
int main(int argc, char **argv)
{
    bool detach = false;
    unsigned seconds = 0;
    for (int c; (c = getopt(argc, argv, "dvnuxt:r:R:T:")) != -1;) switch (c) {
        case 'd': detach = true; break;
        case 'v': verbose = true; break;
        case 'n': dry = true; break;
        case 'u': orient.upside_down = true; break;
        case 'x': orient.swapped = true; break;
        case 't': seconds = (unsigned)atoi(optarg); break;
        case 'r': root = optarg; break;
        case 'R': rotate = optarg; break;
        case 'T': test = optarg; break;
        default: usage();
    }
    if (optind != argc) usage();
    umask(077);
    setvbuf(stderr, NULL, _IOLBF, 0);
    files_root(root);
    char why[PATH_MAX + 64];
    if (!files_ready(why, sizeof why)) {note("not starting: %s", why); return 4;}
    if (test) {
        static char path[PATH_MAX];
        packets = 3;
        snprintf(path, sizeof path, "%s/arena", test);
        arena = open(path, O_RDWR);
        static char state[PATH_MAX];
        snprintf(state, sizeof state, "%s/state", test);
        state_path = state;
        struct timeval wait = {0, 50000};
        setsockopt(packets, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof wait);
    } else {
        if (geteuid()) {note("run as root"); return 2;}
        if (get_number("kern.pong_slpi") != 5) {note("not starting: the sensor DSP is not live (kern.pong_slpi)"); return 3;}
        packets = open("/dev/pongsns", O_RDWR | O_CLOEXEC);
        if (packets < 0) {note("/dev/pongsns: %s", strerror(errno)); return 3;}
        arena = open("/dev/pongsnsmem", O_RDWR | O_CLOEXEC);
        if (arena < 0) note("/dev/pongsnsmem: %s, going on without FastRPC", strerror(errno));
    }
    if (detach) background();
    const struct sigaction act = {.sa_handler = stop};
    sigaction(SIGTERM, &act, NULL);
    sigaction(SIGINT, &act, NULL);
    sigaction(SIGHUP, &act, NULL);
    signal(SIGPIPE, SIG_IGN);

    struct saved before = load(), mine = {.clean = 0};
    boot_id(mine.boot, sizeof mine.boot);
    mine.client = (unsigned)getpid();
    // Ports of one boot must not repeat, or the sensor core could mix two daemons up.
    mine.port = before.port ? before.port + 1 : 0x4100;
    mine.node = before.node;
    mine.service_port = before.service_port;
    ssc_on_accel = on_accel;
    const uint64_t start = now_ms();
    bool router = false, rpc = arena < 0;
    uint64_t ticked = 0, published = 0, listed = 0;
    int code = 0;
    note("pong-sensord %d, files in %s", (int)getpid(), root);
    static uint8_t frame[FRAME_MAX];
    while (!quit) {
        const uint64_t now = now_ms();
        if (seconds && now - start > seconds * 1000ull) break;
        if (!router && link_up("ipcrtr=up")) {
            router = true;
            ssc_start(mine.port, before.clean ? 0 : before.port, before.node, before.service_port);
            save(&mine);
        }
        if (!rpc && link_up("fastrpc=up")) {
            rpc = true;
            if (before.client && !before.clean) rpc_release(before.client);
            rpc_start(mine.client);
        }
        ssize_t n = read(packets, frame, sizeof frame);
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) n = 0;
        if (n < 0) {note("link: %s, the sensor DSP is gone (see kern.pong_slpi_status)", strerror(errno)); code = 5; break;}
        if (n >= 8 && get32(frame + 4) == (size_t)n - 8) {
            if (get16(frame) == ROUTER) ssc_receive(frame + 8, (size_t)n - 8);
            else if (get16(frame) == RPC) rpc_receive(frame + 8, (size_t)n - 8);
        } else if (n > 0) detail("link: %zd odd bytes", n);
        watch_turn();
        if (now - ticked >= 100) {
            ticked = now;
            int m = get_number("kern.pong_sensors_mode");
            if (m > 0 && get_number("kern.pong_rotation_lock") == 1) m &= ~MODE_ROTATE;    // the menu's switch; -1: an older kernel
            if (m >= 0 && (unsigned)m != mode) {
                note("mode: %u", (unsigned)m);
                if (!((unsigned)m & MODE_ROTATE)) turning.failures = 0;
                mode = (unsigned)m;
            }
            if (router) ssc_tick(wanted());
            give_light();
            uint32_t node, port;
            if (ssc_service(&node, &port) && (node != mine.node || port != mine.service_port)) {
                mine.node = node;
                mine.service_port = port;
                save(&mine);
            }
        }
        static uint64_t light_at, near_at, colour_at;
        if (ssc_light.at != light_at || ssc_near.at != near_at || ssc_colour.at != colour_at) {
            char text[200] = "";
            light_at = ssc_light.at;
            near_at = ssc_near.at;
            colour_at = ssc_colour.at;
            int w = 0;
            if (light_at) w = snprintf(text, sizeof text, "lux=%.1f raw=%.1f accuracy=%u kelvin=%d ", (double)ssc_light.v[0], (double)ssc_light.v[1], ssc_light.accuracy, kelvin());
            if (near_at) snprintf(text + w, sizeof text - (size_t)w, "near=%.0f distance=%.0f", (double)ssc_near.v[0], (double)ssc_near.v[1]);
            if (*text) publish("kern.pong_light", text);
        }
        if (now - published >= 1000) {
            published = now;
            char text[990];
            const int w = snprintf(text, sizeof text, "pid=%d up=%llus mode=%u bright=%s rpc=%s calls=%u files=%u missing=%u refused=%u ", (int)getpid(),
                                   (unsigned long long)((now - start) / 1000), mode, bright_text, rpc_phase(), rpc_calls, files_opened, files_missing, files_refused);
            ssc_status(text + w, sizeof text - (size_t)w);
            publish("kern.pong_sensors", text);
        }
        if (now - listed >= 2000) listed = now, write_list();
    }
    write_list();
    note("stopping");
    if (!code) {
        if (router) ssc_stop();
        if (rpc && arena >= 0) rpc_stop();
        usleep(100000);                // let the kernel hand the last packets over before the close drops them
        mine.clean = 1;
    }
    if (router) save(&mine);
    publish("kern.pong_sensors", "daemon stopped");
    return code;
}
