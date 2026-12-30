/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* A pretended secure world for the host test. It writes every call into $FAKE_LOG, in the words of check.py, and answers as the real one
 * would to a finger that is down whenever something is drawn for it. The drawing program is /bin/cat, which echoes its letters just as well. $FAKE_EVENT "target:command:nth:what" makes one call go wrong: timeout, term,
 * segv, or a number for the program's error. $FAKE_REQUESTS are file requests to make during ALGO INIT, their answers go to $FAKE_ANSWERS. */
#include <CommonCrypto/CommonDigest.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "../../../image/package/Gpu/Tee/PongTee.h"

enum {Environment = 100, Registrar = 200, Loader = 300, App = 400, Finger = 0x1234abcd};
static struct {uint8_t *data; uint32_t bytes;} memory[16];
static struct {uint32_t id, memory;} listener[8];
static unsigned listeners, seen[16][64];
static int drawn;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t change = PTHREAD_COND_INITIALIZER;
static enum {Quiet, Asked, Taken, Answered} state;
static uint32_t asked;

static void note(const char *format, ...)
{
    static FILE *f;
    if (!f) {f = fopen(getenv("FAKE_LOG"), "a"); setvbuf(f, NULL, _IOLBF, 1 << 21);}
    va_list list;
    va_start(list, format);
    vfprintf(f, format, list);
    va_end(list);
}
#define ADD(line, ...) snprintf(line + strlen(line), sizeof line - strlen(line), __VA_ARGS__)
static void hex(char *to, const uint8_t *data, uint32_t bytes) {*to = 0; for (uint32_t i = 0; i < bytes; i++) snprintf(to + 2 * i, 3, "%02x", data[i]);}

int fake_open(const char *path) {(void)path; memset(seen, 0, sizeof seen); listeners = 0; note("open\n"); return 77;}
int fake_close(int fd)
{
    (void)fd;
    for (unsigned i = 0; i < 16; i++) {free(memory[i].data); memory[i].data = NULL;}
    note("close\n");
    return 0;
}
int fake_sysctl(const char *name, void *old, size_t *old_bytes, void *new_value, size_t new_bytes)
{
    (void)new_bytes;
    if (!strcmp(name, "kern.pong_finger_light")) {note("light %d\n", *(int *)new_value); return 0;}
    if (!strcmp(name, "kern.pong_haptic")) {note("tick\n"); return 0;}
    static int dark = -1;                       /* $FAKE_DARK: so many looks at the panel find it dark */
    if (dark < 0) dark = getenv("FAKE_DARK") ? atoi(getenv("FAKE_DARK")) : 0;
    if (!strcmp(name, "kern.pong_panel_state")) {*(int *)old = 2; return 0;}
    if (!strcmp(name, "kern.pong_panel_dark")) {if ((*(int *)old = dark > 0)) {dark--; note("dark\n");} return 0;}
    if (dark) note("touch in the dark\n");
    *old_bytes = (size_t)snprintf(old, *old_bytes, "%d 550 2200", drawn != 0) + 1;
    return 0;
}
ssize_t fake_write(int fd, const void *data, size_t bytes)
{
    drawn = *(const char *)data - '0';
    note("light draw %d\n", drawn);
    return write(fd, data, bytes);
}

static void ask_for_files(void)
{
    const char *from = getenv("FAKE_REQUESTS");
    if (!from) return;
    FILE *in = fopen(from, "rb"), *out = fopen(getenv("FAKE_ANSWERS"), "wb");
    uint32_t head[3], file = 0;                 /* listener, 1 = put the last file number in, bytes */
    while (fread(head, 12, 1, in) == 1) {
        unsigned i = 0;
        while (listener[i].id != head[0]) i++;
        uint8_t *m = memory[listener[i].memory].data;
        memset(m, 0, memory[listener[i].memory].bytes);
        fread(m, 1, head[2], in);
        const uint32_t op = *(uint32_t *)(void *)m;
        if (head[1]) memcpy(m + 4, &file, 4);
        pthread_mutex_lock(&lock);
        state = Asked; asked = head[0];
        pthread_cond_broadcast(&change);
        while (state != Answered) pthread_cond_wait(&change, &lock);
        state = Quiet;
        pthread_mutex_unlock(&lock);
        if (head[0] == 10 && (op == 0x202 || op == 0x206)) memcpy(&file, m + 4, 4);
        fwrite(m, 1, head[0] == 10 ? 0x10000 : 0x7e000, out);
    }
    fclose(in); fclose(out);
}
static int32_t program(struct pong_tee_invoke *v)
{
    uint8_t *m = memory[v->arg[6].object - PONG_TEE_MEMORY(0)].data;
    uint32_t *w = (uint32_t *)(void *)m, error = 0;
    const uint32_t target = w[1] - 1000, command = w[2], nth = seen[target & 15][command & 63]++;
    if (target == 0 && command == 10) error = 0x3ec;
    if (target == 1 && command == 0) ask_for_files();
    if (target == 1 && command == 1) {          /* 3, 2, the same place again, 1, 0 left */
        static const uint8_t left[] = {3, 2, 2, 1, 0};
        if (nth == 2) error = 0x417;
        else {w[7] = 0; w[8] = Finger; w[10] = left[nth > 4 ? 4 : nth];}
    }
    if (target == 1 && command == 2) {error = nth == 0 ? 0x3f0 : nth == 1 ? 0x3f6 : 0; if (!error) w[12] = Finger;}
    unsigned t, c, n; char what[16];
    if (getenv("FAKE_EVENT") && sscanf(getenv("FAKE_EVENT"), "%u:%u:%u:%15s", &t, &c, &n, what) == 4 && t == target && c == command && n == nth) {
        if (!strcmp(what, "timeout")) return -1;
        if (!strcmp(what, "term")) {kill(getpid(), SIGTERM); pause();}
        if (!strcmp(what, "segv")) *(volatile int *)8 = 1;
        error = (uint32_t)strtoul(what, NULL, 0);
        unsetenv("FAKE_EVENT");
    }
    w[3] = error;
    return 0;
}
static int invoke(struct pong_tee_invoke *v)
{
    static char line[1 << 21], text[1 << 20];
    unsigned last = 0;
    snprintf(line, sizeof line, "call %u %u", v->object, v->op);
    for (unsigned i = 0; i < v->count; i++) {
        const struct pong_tee_arg *a = &v->arg[i];
        const uint32_t m = a->object - PONG_TEE_MEMORY(0);
        if (a->type < last) {note("arguments out of order\n"); errno = EINVAL; return -1;}
        last = a->type;
        if (a->type == PongTeeIn) {hex(text, (void *)(uintptr_t)a->data, a->size); strcat(strcat(line, " in:"), text);}
        else if (a->type == PongTeeOut) {memset((void *)(uintptr_t)a->data, 0, a->size); ADD(line, " out:%u", a->size);}
        else if (a->type == PongTeeObjectOut) strcat(line, " new");
        else if (!a->object) strcat(line, " none");
        else if (m >= 16) ADD(line, " listener:%u", a->object - PONG_TEE_LISTENER(0));
        else if (v->object == Loader) {
            uint8_t sum[32];
            CC_SHA256(memory[m].data, memory[m].bytes, sum);
            hex(text, sum, 32);
            strcat(strcat(line, " sha256:"), text);
        } else if (v->object == App && i == 6) {        /* the command, without the zeros behind it */
            uint32_t n = memory[m].bytes;
            while (n && !memory[m].data[n - 1]) n--;
            hex(text, memory[m].data, n);
            ADD(line, " memory:%u:", memory[m].bytes);
            strcat(line, text);
        } else ADD(line, " memory:%u", memory[m].bytes);
    }
    note("%s\n", line);
    v->result = 0;
    struct pong_tee_arg *new = &v->arg[v->count - 1];
    if (v->object == PONG_TEE_ROOT) new->object = Environment;
    else if (v->object == Environment) new->object = *(uint32_t *)(uintptr_t)v->arg[0].data == 87 ? Registrar : Loader;
    else if (v->object == Registrar) {
        listener[listeners].id = v->arg[1].object - PONG_TEE_LISTENER(0);
        listener[listeners++].memory = v->arg[2].object - PONG_TEE_MEMORY(0);
    } else if (v->object == Loader) new->object = App;
    else if (v->object == App && v->arg[6].object) {if (program(v)) {errno = ETIMEDOUT; return -1;}}
    return 0;
}
int fake_ioctl(int fd, unsigned long command, void *data)
{
    (void)fd;
    if (command == PONG_TEE_ALLOC) {
        struct pong_tee_alloc *a = data;
        a->id = 0;
        while (memory[a->id].data) a->id++;
        memory[a->id].data = calloc(1, a->size);
        memory[a->id].bytes = a->size;
    } else if (command == PONG_TEE_FREE) {errno = EBUSY; return -1;}
    else if (command == PONG_TEE_COPY) {
        const struct pong_tee_copy *c = data;
        if (c->offset + (uint64_t)c->size > memory[c->id].bytes) {errno = EINVAL; return -1;}
        uint8_t *at = memory[c->id].data + c->offset, *mine = (void *)(uintptr_t)c->data;
        if (c->write) memcpy(at, mine, c->size); else memcpy(mine, at, c->size);
    } else if (command == PONG_TEE_INVOKE) return invoke(data);
    else if (command == PONG_TEE_SENSOR) note("power %u %u\n", ((struct pong_tee_sensor *)data)->power, ((struct pong_tee_sensor *)data)->reset_ms);
    else if (command == PONG_TEE_WAIT) {
        struct pong_tee_call *c = data;
        struct timespec end;
        int error = 0;
        clock_gettime(CLOCK_REALTIME, &end);
        end.tv_nsec += c->timeout_ms * 1000000l;
        end.tv_sec += end.tv_nsec / 1000000000; end.tv_nsec %= 1000000000;
        pthread_mutex_lock(&lock);
        while (state != Asked && !error) error = pthread_cond_timedwait(&change, &lock, &end);
        if (state == Asked) {state = Taken; c->listener = asked; error = 0;}
        pthread_mutex_unlock(&lock);
        if (error) {errno = error; return -1;}
    } else if (command == PONG_TEE_ANSWER) {
        pthread_mutex_lock(&lock);
        state = Answered;
        pthread_cond_broadcast(&change);
        pthread_mutex_unlock(&lock);
    } else {errno = ENOTTY; return -1;}
    return 0;
}
