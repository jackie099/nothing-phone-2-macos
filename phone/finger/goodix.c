/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* See goodix.h. The numbers here were read out of Nothing's libgf_hal.so and proven on the phone under Linux; the story behind each is in
 * notes/fingerprint-feasibility.md. */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <os/log.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include "../../image/package/Gpu/Tee/PongTee.h"
#include "goodix.h"

#ifndef TEE_OPEN                            /* the host test puts a pretended secure world here */
#define TEE_OPEN(path) open(path, O_RDWR | O_CLOEXEC)
#define TEE_IOCTL ioctl
#define TEE_CLOSE close
#endif
#define NAME "goodixfp64"
#define PATIENCE_MS 250u                    /* how long the file thread looks for a request before it checks whether a call still runs */

enum {CommandBytes = 512 << 10, CarveoutBytes = 2 << 20, HeaderBytes = 64};
enum {Bio = 0, Algo = 1, Sensor = 2, Test = 3};                 /* targets */
enum {OpenListeners = 87, OpenLoader = 122};                    /* services of the secure world */
/* 11 (time) and 0x3000 are not served, only answered: registered because every proven run under Linux had them. */
static const struct {uint32_t id, bytes;} kListener[GoodixListeners] =
    {{GoodixGpFile, GoodixGpFileBytes}, {11, 0x5000}, {0x3000, 0x1000}, {GoodixFs, GoodixFsBytes}};

int goodix_talk;

void goodix_say(const char *format, ...)
{
    char line[256];
    const int error = errno;
    va_list list;
    va_start(list, format);
    vsnprintf(line, sizeof line, format, list);
    va_end(list);
    static os_log_t log;
    if (!log) log = os_log_create("org.unixnu.pong.finger", "sensor");
    os_log_error(log, "%{public}s", line);
    if (goodix_talk) fprintf(stderr, "%s\n", line);
    errno = error;
}
static double now_ms(void) {return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6;}
static void step(const char *name, double since, const char *format, long value)
{
    if (!goodix_talk) return;
    printf("%8.1f ms  %-22s ", now_ms() - since, name);
    printf(format, value);
    putchar('\n');
    fflush(stdout);
}

int goodix_private(const char *folder)
{
    struct stat s;
    if (lstat(folder, &s)) {goodix_say("%s: %s", folder, strerror(errno)); return -1;}
    if (S_ISDIR(s.st_mode) && !s.st_uid && (s.st_mode & 07777) == 0700) return 0;
    goodix_say("%s has to be a folder of root with mode 0700", folder);
    errno = EPERM;
    return -1;
}

/* ---- the program's image ---- */
static uint8_t *read_part(const char *firmware, const char *suffix, size_t *bytes)
{
    char path[PATH_MAX];
    struct stat s;
    uint8_t *data = NULL;
    snprintf(path, sizeof path, "%s/%s.%s", firmware, NAME, suffix);
    const int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd >= 0 && !fstat(fd, &s) && S_ISREG(s.st_mode) && s.st_size > 0 && s.st_size <= PONG_TEE_MEMORY_MAX && (data = malloc((size_t)s.st_size)) &&
        read(fd, data, (size_t)s.st_size) != s.st_size) {free(data); data = NULL; errno = EIO;}
    if (!data) goodix_say("%s: %s", path, strerror(errno ? errno : EINVAL));
    else *bytes = (size_t)s.st_size;
    if (fd >= 0) close(fd);
    return data;
}
/* Android ships the program in pieces: .mdt has the ELF headers, .bNN is the segment of program header NN. */
uint8_t *goodix_image(const char *firmware, uint32_t *bytes)
{
    size_t head = 0, need;
    uint8_t *mdt = read_part(firmware, "mdt", &head), *image = NULL;
    if (!mdt) return NULL;
    struct {uint64_t at, bytes; uint8_t *data;} part[32] = {{0}};
    uint64_t table = 0;
    uint16_t each = 0, count = 0;
    bool good = head >= 64 && !memcmp(mdt, "\177ELF\2\1", 6);           /* 64 bit, little endian */
    if (good) {
        memcpy(&table, mdt + 32, 8);
        memcpy(&each, mdt + 54, 2);
        memcpy(&count, mdt + 56, 2);
        good = count && count <= 32 && each >= 56 && table <= head && (uint64_t)count * each <= head - table;
    }
    need = head;
    for (unsigned i = 0; good && i < count; i++) {
        const uint8_t *p = mdt + table + i * each;
        size_t got = 0;
        char suffix[8];
        memcpy(&part[i].at, p + 8, 8);
        memcpy(&part[i].bytes, p + 32, 8);
        if (!part[i].bytes) continue;
        snprintf(suffix, sizeof suffix, "b%02u", i);
        good = part[i].at <= PONG_TEE_MEMORY_MAX && part[i].bytes <= PONG_TEE_MEMORY_MAX - part[i].at &&
            (part[i].data = read_part(firmware, suffix, &got)) && got == part[i].bytes;
        if (good && part[i].at + got > need) need = part[i].at + got;
    }
    if (good && (image = calloc(1, need))) {
        memcpy(image, mdt, head);
        for (unsigned i = 0; i < count; i++) if (part[i].data) memcpy(image + part[i].at, part[i].data, part[i].bytes);
        /* some segments lie over each other; then they have to say the same */
        for (unsigned i = 0; i < count; i++) if (part[i].data && memcmp(image + part[i].at, part[i].data, part[i].bytes)) good = false;
    }
    for (unsigned i = 0; i < 32; i++) free(part[i].data);
    free(mdt);
    if (good && image) {*bytes = (uint32_t)need; return image;}
    free(image);
    goodix_say("the program in %s is damaged", firmware);
    errno = EBADF;
    return NULL;
}

/* ---- the way into the secure world ---- */
static struct pong_tee_arg in(const void *data, uint32_t bytes) {return (struct pong_tee_arg){PongTeeIn, 0, (uintptr_t)data, bytes, 0};}
static struct pong_tee_arg out(void *data, uint32_t bytes) {return (struct pong_tee_arg){PongTeeOut, 0, (uintptr_t)data, bytes, 0};}
static struct pong_tee_arg object(uint32_t number) {return (struct pong_tee_arg){PongTeeObjectIn, number, 0, 0, 0};}

/* 0, or -1 with errno; g->qtee says whether the secure world itself refused. While it runs, the file thread listens. */
static int invoke(struct goodix *g, struct pong_tee_invoke *v)
{
    pthread_mutex_lock(&g->lock);
    g->calling = true;
    pthread_cond_signal(&g->wake);
    pthread_mutex_unlock(&g->lock);
    int r;
    while ((r = TEE_IOCTL(g->device, PONG_TEE_INVOKE, v)) && errno == EINTR);
    const int error = errno;
    pthread_mutex_lock(&g->lock);
    g->calling = false;
    pthread_mutex_unlock(&g->lock);
    g->qtee = r ? 0 : v->result;
    errno = r ? error : EPROTO;
    return r || v->result ? -1 : 0;
}
static int get_object(struct goodix *g, uint32_t from, uint32_t op, const void *data, uint32_t bytes, uint32_t *object)
{
    struct pong_tee_invoke v = {.object = from, .op = op, .count = 2, .arg = {in(data, bytes), {.type = PongTeeObjectOut}}};
    if (invoke(g, &v)) return -1;
    *object = v.arg[1].object;
    return 0;
}
/* Everybody who wants a service logs in first. This is the plain way with a credential, a CBOR map {1: 0, 6: 0} (user 0, no flags). The
 * other one, op 5 with an empty object, is what Linux's kernel does for itself and UniXNU on the SM8550; here QTEE refuses it (2). */
static int log_in(struct goodix *g, uint32_t *environment)
{
    static const uint8_t credential[13] = {0xa2, 0x01, 0x00, 0x06, 0x1b};
    return get_object(g, PONG_TEE_ROOT, 1, credential, sizeof credential, environment);
}
static int open_service(struct goodix *g, uint32_t environment, uint32_t service, uint32_t *object)
{
    return get_object(g, environment, 0, &service, 4, object);
}
static int allocate(struct goodix *g, uint32_t bytes, uint32_t *id, uint32_t *got)
{
    struct pong_tee_alloc a = {bytes, 0};
    if (TEE_IOCTL(g->device, PONG_TEE_ALLOC, &a)) return -1;
    *id = a.id;
    if (got) *got = a.size;
    return 0;
}
static int copy(struct goodix *g, uint32_t id, uint32_t offset, void *data, uint32_t bytes, bool write)
{
    struct pong_tee_copy c = {id, offset, (uintptr_t)data, bytes, write};
    return TEE_IOCTL(g->device, PONG_TEE_COPY, &c);
}

/* ---- the thread that serves the program's files. It only looks for requests while a call runs, and sleeps otherwise. ---- */
static void serve_one(struct goodix *g, uint32_t listener)
{
    unsigned i = 0;
    int32_t answer = 0;
    while (i < GoodixListeners && kListener[i].id != listener) i++;
    if (i < GoodixListeners && (listener == GoodixFs || listener == GoodixGpFile)) {
        uint32_t bytes = 0;
        answer = copy(g, g->listener[i], 0, g->request, GoodixRequestHead, false);
        if (!answer) bytes = goodix_files_request(listener, g->request);
        if (bytes > GoodixRequestHead)
            answer = copy(g, g->listener[i], GoodixRequestHead, g->request + GoodixRequestHead, bytes - GoodixRequestHead, false);
        if (!answer) answer = copy(g, g->listener[i], 0, g->request, goodix_files_serve(&g->files, listener, g->request), true);
    }
    TEE_IOCTL(g->device, PONG_TEE_ANSWER, &answer);
}
static void *serve(void *arg)
{
    struct goodix *g = arg;
    pthread_setname_np("goodix files");
    pthread_mutex_lock(&g->lock);
    while (!g->stop) {
        if (!g->calling) {pthread_cond_wait(&g->wake, &g->lock); continue;}
        pthread_mutex_unlock(&g->lock);
        struct pong_tee_call c = {.timeout_ms = PATIENCE_MS};
        if (!TEE_IOCTL(g->device, PONG_TEE_WAIT, &c)) serve_one(g, c.listener);
        else if (errno != ETIMEDOUT && errno != EINTR) usleep(10000);
        pthread_mutex_lock(&g->lock);
    }
    pthread_mutex_unlock(&g->lock);
    return NULL;
}
static int listen_for_files(struct goodix *g, uint32_t environment)
{
    for (unsigned i = 0; i < GoodixListeners; i++) {
        uint32_t service;
        if (open_service(g, environment, OpenListeners, &service) || allocate(g, kListener[i].bytes, &g->listener[i], NULL)) return -1;
        struct pong_tee_invoke v = {.object = service, .op = 0, .count = 3,
            .arg = {in(&kListener[i].id, 4), object(PONG_TEE_LISTENER(kListener[i].id)), object(PONG_TEE_MEMORY(g->listener[i]))}};
        if (invoke(g, &v) && g->qtee != 99) return -1;              /* 99: there is one already */
    }
    if (pthread_create(&g->server, NULL, serve, g)) return -1;
    g->serving = true;
    return 0;
}

/* ---- loading ---- */
static int load(struct goodix *g, uint32_t environment, const char *firmware)
{
    uint32_t loader, bytes = 0, id = 0;
    double t = now_ms();
    uint8_t *image = goodix_image(firmware, &bytes);
    if (!image) return -1;
    step("read the program", t, "%ld bytes", bytes);
    t = now_ms();
    int r = open_service(g, environment, OpenLoader, &loader);
    if (!r) r = allocate(g, bytes, &id, NULL);
    if (!r) r = copy(g, id, 0, image, bytes, true);
    free(image);
    if (r) return -1;
    struct pong_tee_invoke v = {.object = loader, .op = 0, .count = 3,
        .arg = {in(NAME, sizeof NAME - 1), object(PONG_TEE_MEMORY(id)), {.type = PongTeeObjectOut}}};
    r = invoke(g, &v);
    step("load the program", t, "qtee %ld", g->qtee);
    if (r) return -1;
    g->app = v.arg[2].object;
    TEE_IOCTL(g->device, PONG_TEE_FREE, &id);       /* 13 MB; the kernel refuses as long as the secure world holds on to them */
    return 0;
}
static int open_device(void)
{
    int one = 1, fd = TEE_OPEN(PONG_TEE_PATH);
    if (fd < 0 && errno == ENOENT && !sysctlbyname("kern.pong_tee", NULL, NULL, &one, sizeof one)) fd = TEE_OPEN(PONG_TEE_PATH);
    return fd;
}
int goodix_open(struct goodix *g, const char *firmware, const char *files)
{
    uint32_t environment;
    const char *what = "files";
    double t = now_ms();
    memset(g, 0, sizeof *g);
    g->files.root = -1;
    pthread_mutex_init(&g->lock, NULL);
    pthread_cond_init(&g->wake, NULL);
    struct pong_tee_sensor sensor = {.power = 1, .reset_ms = 3};
    if ((g->device = open_device()) < 0) {what = PONG_TEE_PATH; goto bad;}
    g->answer = malloc(CommandBytes);
    g->request = malloc(GoodixGpFileBytes);
    if (!g->answer || !g->request || goodix_files_open(&g->files, files)) goto bad;
    what = "sensor power";
    if (TEE_IOCTL(g->device, PONG_TEE_SENSOR, &sensor)) goto bad;
    usleep(50000);
    step(what, t, "line %ld", sensor.level);
    t = now_ms();
    what = "log in";
    if (log_in(g, &environment)) goto bad;
    step(what, t, "qtee %ld", g->qtee);
    t = now_ms();
    what = "listeners";
    if (listen_for_files(g, environment)) goto bad;
    step(what, t, "qtee %ld", g->qtee);
    what = "load";
    if (load(g, environment, firmware)) goto bad;
    what = "memory";
    if (allocate(g, CommandBytes, &g->command, NULL) || allocate(g, CarveoutBytes, &g->carveout, &g->carveout_bytes)) goto bad;
    return 0;
bad:
    goodix_say("fingerprint sensor: %s: %s (qtee %d)", what, strerror(errno), g->qtee);
    goodix_close(g);
    return -1;
}
void goodix_close(struct goodix *g)
{
    const int error = errno;
    if (g->serving) {
        pthread_mutex_lock(&g->lock);
        g->stop = true;
        pthread_cond_signal(&g->wake);
        pthread_mutex_unlock(&g->lock);
        pthread_join(g->server, NULL);
        g->serving = false;
    }
    if (g->device >= 0) {
        struct pong_tee_sensor off = {0};
        TEE_IOCTL(g->device, PONG_TEE_SENSOR, &off);
        TEE_CLOSE(g->device);               /* the kernel unloads the program and frees all memory */
        g->device = -1;
    }
    goodix_files_close(&g->files);
    free(g->answer);
    free(g->request);
    g->answer = g->request = NULL;
    pthread_cond_destroy(&g->wake);
    pthread_mutex_destroy(&g->lock);
    errno = error;
}

/* ---- commands ---- */
static const char *name_of(uint32_t target, uint32_t command)
{
    static const struct {uint8_t target, command; const char *name;} known[] = {
        {Bio, 0, "SETACTIVITY_GROUP"}, {Bio, 1, "AUTHENTICATE"}, {Bio, 2, "PRE_ENROLL"}, {Bio, 3, "ENROLL"}, {Bio, 4, "POST_ENROLL"}, {Bio, 6, "REMOVE"},
        {Bio, 8, "CANCEL"}, {Bio, 9, "SAVE_TEMPLATES"}, {Bio, 10, "SET_HMAC_KEY"}, {Bio, 11, "SCREEN_STATE"}, {Bio, 12, "POST_AUTHENTICATE"},
        {Bio, 13, "INIT_FINISHED"}, {Algo, 0, "ALGO INIT"}, {Algo, 1, "ALGO ENROLL"}, {Algo, 2, "ALGO AUTHENTICATE"}, {Sensor, 0, "PRE_DETECT"},
        {Sensor, 1, "DETECT_SENSOR"}, {Sensor, 2, "SENSOR INIT"}, {Sensor, 3, "CAPTURE_IMG"}, {Sensor, 9, "WAKEUP"}, {Sensor, 14, "SET_EXPO"},
        {Test, 3, "UNTRUST_ENROLL"}, {Test, 4, "GET_BMD_DATA"}, {Test, 45, "GET_EXPO_LEVEL"}};
    for (unsigned i = 0; i < sizeof known / sizeof *known; i++) if (known[i].target == target && known[i].command == command) return known[i].name;
    return "?";
}
/* What Nothing's service puts into the header: the time of day here, in ms. */
static uint64_t time_of_day(void)
{
    struct timeval now;
    struct tm local;
    gettimeofday(&now, NULL);
    localtime_r(&now.tv_sec, &local);
    return (uint64_t)((local.tm_hour * 60 + local.tm_min) * 60 + local.tm_sec) * 1000 + (uint64_t)now.tv_usec / 1000;
}
/* The command lies in shared memory and the program answers in place: +4 1000 + target, +8 command, +0xc error, then the fields. Around it
 * goes a header of 64 bytes: +0 address of the command, +8 its length, +0xc sequence, +0x10 time, +0x18 log level, +0x1c result, +0x20
 * address of the carveout, +0x28 its length. The secure world writes the two addresses in, at the offsets named in `where`. */
int goodix_call(struct goodix *g, uint32_t target, uint32_t command, uint32_t length, uint32_t answer, const struct goodix_field *field, unsigned fields)
{
    const double t = now_ms();
    uint8_t header[HeaderBytes] = {0}, header_back[HeaderBytes], extra[HeaderBytes] = {0}, extra_back[HeaderBytes];
    const uint32_t where[2] = {0, 0x20}, is64 = 1, start[3] = {1000 + target, command, 0};
    if (answer < 0x10) answer = 0x10;
    if (length < answer || length > CommandBytes) {errno = EINVAL; return -1;}
    memset(g->answer, 0, CommandBytes);
    memcpy(g->answer + 4, start, sizeof start);
    for (unsigned i = 0; i < fields; i++) {
        if (field[i].at > length || field[i].bytes > length - field[i].at) {errno = EINVAL; return -1;}
        memcpy(g->answer + field[i].at, field[i].data, field[i].bytes);
    }
    const uint64_t ms = time_of_day();
    memcpy(header + 8, &length, 4);
    memcpy(header + 0xc, &(uint32_t){++g->sequence}, 4);
    memcpy(header + 0x10, &ms, 8);
    memcpy(header + 0x28, &g->carveout_bytes, 4);
    struct pong_tee_invoke v = {.object = g->app, .op = 0, .count = 10, .arg = {
        in(header, HeaderBytes), in(extra, HeaderBytes), in(where, sizeof where), in(&is64, 4), out(header_back, HeaderBytes), out(extra_back, HeaderBytes),
        object(PONG_TEE_MEMORY(g->command)), object(PONG_TEE_MEMORY(g->carveout)), object(0), object(0)}};
    g->qtee = 0;
    if (copy(g, g->command, 0, g->answer, CommandBytes, true) || invoke(g, &v) || copy(g, g->command, 0, g->answer, answer, false)) {
        goodix_say("%s did not get through: %s (qtee %d)", name_of(target, command), strerror(errno), g->qtee);
        return -1;
    }
    const uint32_t error = goodix_word(g->answer, 0xc);
    step(name_of(target, command), t, "0x%lx", error);
    return error > INT_MAX ? GoodixGeneric : (int)error;
}
#define COUNT(list) (sizeof(list) / sizeof *(list))
#define SEND(g, target, command, length, answer, ...) \
    goodix_call(g, target, command, length, answer, (const struct goodix_field[]){__VA_ARGS__}, COUNT(((const struct goodix_field[]){__VA_ARGS__})))
#define ASK(g, target, command, length) goodix_call(g, target, command, length, 0, NULL, 0)

int goodix_detect(struct goodix *g, void (*show)(const char *, int, const uint8_t *, uint32_t))
{
    static const uint8_t command[3] = {9, 0, 1}, length[3] = {0x20, 0x1c, 0x2c};
    int first = 0;
    for (unsigned i = 0; i < 3; i++) {
        /* WAKEUP opens the way to the sensor; without it everything answers 0x401. +0x1d is the display it lies under, 0xff = any. */
        const int r = goodix_call(g, Sensor, command[i], length[i], length[i], &(const struct goodix_field)GOODIX_U8(0x1d, 0xff), !i);
        if (r < 0) return -1;
        if (r) goodix_say("%s: 0x%x", name_of(Sensor, command[i]), r);
        if (!first) first = r;
        if (show) show(name_of(Sensor, command[i]), r, g->answer, length[i]);
    }
    return first;
}
/* A greeting of Android's service, meant for its key store. Its answer goes into SET_HMAC_KEY, which refuses it (0x3ec); the stock order
 * has both, and so had every run that worked. */
static int greet(struct goodix *g)
{
    static const uint32_t hello[2] = {0x205, 2}, one = 1;
    uint8_t zero[256] = {0}, back[8], key[256] = {0};
    struct pong_tee_invoke v = {.object = g->app, .op = 0, .count = 10,
        .arg = {in(hello, 8), in(zero, 256), in(NULL, 0), in(&one, 4), out(back, 8), out(key, 256), object(0), object(0), object(0), object(0)}};
    if (invoke(g, &v)) {
        if (!g->qtee) return -1;
        memset(key, 0, sizeof key);
    }
    const int r = SEND(g, Bio, 10, 0x11c, 0, {0x1c, sizeof key, key});
    memset_s(key, sizeof key, 0, sizeof key);
    return r < 0 ? -1 : 0;
}
int goodix_init(struct goodix *g)
{
    static const char group[] = "/data/vendor_de/0/fpdata/";
    int r;
    if (greet(g) || goodix_detect(g, NULL) < 0) return -1;
    if ((r = SEND(g, Sensor, 2, 0x308, 0, GOODIX_U8(0x304, 1))) || (r = SEND(g, Algo, 0, 0xb4, 0, GOODIX_U8(0x24, 1)))) {
        if (r > 0) goodix_say("the sensor or its matcher does not start: 0x%x", r);
        return r;
    }
    if ((r = ASK(g, Bio, 13, 0x1c)) > 0) goodix_say("INIT_FINISHED: 0x%x", r);
    if (r < 0 || SEND(g, Bio, 0, 0x120, 0, {0x20, sizeof group, group}) < 0 ||      /* where group 0 has its templates */
        SEND(g, Bio, 11, 0x24, 0, GOODIX_U32(0x1c, 1)) < 0 || ASK(g, Test, 45, 0x1c) < 0) return -1;
    return 0;
}
int goodix_capture(struct goodix *g, int what)
{
    if (SEND(g, Sensor, 14, 0x1c, 0, GOODIX_U8(0x10, 1)) < 0) return -1;            /* exposure 1, as the stock service */
    const int r = SEND(g, Sensor, 3, 0x28, 0, GOODIX_U32(0x20, what));
    if (r) return r;
    /* The stock service fetches a preview here, so the program is asked for it, but the picture stays where it is and is wiped. */
    if (ASK(g, Test, 4, 0x2a050) < 0) return -1;
    memset(g->answer, 0, CommandBytes);
    return copy(g, g->command, 0, g->answer, CommandBytes, true);
}
int goodix_cancel(struct goodix *g) {return ASK(g, Bio, 8, 0x1c);}

int goodix_enroll_begin(struct goodix *g)
{
    /* "untrusted": without the proof of a typed password that Android's key store would sign */
    if (SEND(g, Test, 3, 0x20, 0, GOODIX_U32(0x1c, 1)) < 0 || ASK(g, Bio, 2, 0x28) < 0) return -1;
    return ASK(g, Bio, 3, 0x6c);
}
int goodix_enroll_step(struct goodix *g, uint32_t *remaining, uint32_t *group, uint32_t *finger)
{
    const int r = goodix_call(g, Algo, 1, 0x30, 0x30, NULL, 0);
    if (r) return r;
    *group = goodix_word(g->answer, 0x1c);
    *finger = goodix_word(g->answer, 0x20);
    *remaining = goodix_word(g->answer, 0x28) & 0xffff;
    return 0;
}
int goodix_enroll_save(struct goodix *g, uint32_t group, uint32_t finger)
{
    const int r = SEND(g, Bio, 9, 0x24, 0, GOODIX_U32(0x1c, group), GOODIX_U32(0x20, finger));
    if (r) return r;
    return ASK(g, Bio, 4, 0x1c) < 0 ? -1 : 0;
}
int goodix_match_begin(struct goodix *g) {return ASK(g, Bio, 1, 0x30);}
int goodix_match_step(struct goodix *g, uint32_t *finger)
{
    const int r = SEND(g, Algo, 2, 0xa0, 0xa0, GOODIX_U32(0x24, 1), GOODIX_U32(0x58, 2), GOODIX_U32(0x90, -1000), GOODIX_U32(0x94, -1000));
    *finger = r ? 0 : goodix_word(g->answer, 0x30);
    return r;
}
int goodix_match_done(struct goodix *g) {return ASK(g, Bio, 12, 0x30);}
int goodix_remove(struct goodix *g, uint32_t finger) {return SEND(g, Bio, 6, 0x78, 0, GOODIX_U32(0x20, finger));}
