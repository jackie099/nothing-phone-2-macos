// SPDX-License-Identifier: BSD-2-Clause-Patent
// The files the sensor domain reads while it starts: apps_std over FastRPC. Paths are matched against a fixed
// table and resolved below one directory, reads only. Everything else, writes included, is refused: the sensor
// core tries to store calibration, is told no, and carries on.
#include "sensord.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

enum {EFAILED = 1, ENOMEMORY = 2, EBADPARM = 14, EUNSUPPORTED = 20};
enum {M_FFLUSH = 2, M_FCLOSE = 3, M_FREAD = 4, M_FSEEK = 9, M_FOPEN_ENV = 19, M_OPENDIR = 26, M_CLOSEDIR = 27, M_READDIR = 28, M_MKDIR = 29, M_STAT = 31};
#define SLOTS 64
static char root[PATH_MAX / 2];
static struct {int fd; DIR *dir; bool used;} slots[SLOTS];
unsigned files_opened, files_missing, files_refused;

// The longest prefix wins. sns_reg.conf names the registry with "registry/registry" and looks for the version
// file one level up, so the directory that holds both is mapped as a whole.
static const struct {const char *from, *to;} table[] = {
    {"/mnt/vendor/persist/sensors/registry", "registry"},
    {"/persist/sensors/registry", "registry"},
    {"/mnt/vendor/persist/sns/sensors/registry", "registry"},
    {"/vendor/etc/sensors/config", "config"},
    {"/vendor/etc/sensors/registry/config", "config"},
    {"/system/vendor/etc/sensors/config", "config"},
    {"/vendor/etc/sensors/sns_reg_config", "sns_reg.conf"},
    {"/system/vendor/etc/sensors/sns_reg_config", "sns_reg.conf"},
    {"/vendor/etc/acdbdata", "acdb"},
    {"/sys/devices/soc0", "soc0"},
    {"/usr/lib/qcom/adsp", "sdsp"},
};
void files_root(const char *path) {snprintf(root, sizeof root, "%s", path);}

// Collapses "//", "." and ".." without touching the disk, so no answer can point outside the table.
static bool tidy(const char *path, char *out, size_t size)
{
    size_t used = 0;
    out[0] = 0;
    while (*path) {
        while (*path == '/') path++;
        size_t n = strcspn(path, "/");
        if (!n) break;
        if (n == 2 && path[0] == '.' && path[1] == '.') {
            while (used && out[used - 1] != '/') used--;
            if (used) used--;
        } else if (!(n == 1 && path[0] == '.')) {
            if (used + n + 2 > size) return false;
            out[used++] = '/';
            memcpy(out + used, path, n);
            used += n;
        }
        out[used] = 0;
        path += n;
    }
    return true;
}
static bool locate(const char *asked, char *out, size_t size)
{
    char clean[512];
    size_t best = 0;
    const char *to = NULL;
    if (!tidy(asked, clean, sizeof clean)) return false;
    for (size_t i = 0; i < sizeof table / sizeof *table; i++) {
        const size_t n = strlen(table[i].from);
        if (n > best && !strncmp(clean, table[i].from, n) && (!clean[n] || clean[n] == '/')) best = n, to = table[i].to;
    }
    return to && snprintf(out, size, "%s/%s%s", root, to, clean + best) < (int)size;
}
static int slot(void)
{
    // 0 is a valid descriptor to the DSP, but an easy one to confuse with "none".
    for (int i = 1; i < SLOTS; i++) if (!slots[i].used) return i;
    return -1;
}
static void drop(uint32_t s)
{
    if (slots[s].dir) closedir(slots[s].dir);
    else close(slots[s].fd);
    memset(&slots[s], 0, sizeof slots[s]);
}
static bool valid(uint64_t s, bool dir) {return s < SLOTS && slots[s].used && dir == (slots[s].dir != NULL);}
static bool terminated(const uint8_t *p, uint32_t n) {return n && !p[n - 1];}

static uint32_t open_env(const uint8_t *const in[], const uint32_t length[], struct reply *r)
{
    char asked[600], path[PATH_MAX];
    for (unsigned i = 1; i < 5; i++) if (i != 2 && !terminated(in[i], length[i])) return EBADPARM;   // 2 is the separator
    const char *env = (const char *)in[1], *name = (const char *)in[3], *mode = (const char *)in[4];
    if (*mode != 'r' || strchr(mode, '+')) {
        files_refused++;
        detail("files: refused to write %s", name);
        return EUNSUPPORTED;
    }
    const char *base = !strcmp(env, "ADSP_LIBRARY_PATH") ? "/usr/lib/qcom/adsp" : !strcmp(env, "ADSP_AVS_CFG_PATH") ? "/vendor/etc/acdbdata" : NULL;
    if (!base) {note("files: unknown search path %s", env); return EBADPARM;}
    if (*name == '/') snprintf(asked, sizeof asked, "%s", name);
    else snprintf(asked, sizeof asked, "%s/%s", base, name);
    const int s = slot();
    if (s < 0) {note("files: all %u descriptors are open", SLOTS); return EFAILED;}
    struct stat st;
    const int fd = locate(asked, path, sizeof path) ? open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW) : -1;
    if (fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode)) {
        if (fd >= 0) close(fd);
        files_missing++;
        note("files: no %s", asked);
        return EFAILED;
    }
    slots[s].fd = fd;
    slots[s].used = true;
    files_opened++;
    detail("files: open %s -> %d", asked, s);
    put32(r->head, (uint32_t)s);
    return 0;
}
static uint32_t status(const char *name, struct reply *r)
{
    char asked[600], path[PATH_MAX];
    struct stat st;
    if (*name == '/') snprintf(asked, sizeof asked, "%s", name);
    else snprintf(asked, sizeof asked, "/usr/lib/qcom/adsp/%s", name);
    if (!locate(asked, path, sizeof path) || stat(path, &st)) {
        files_missing++;
        note("files: no %s to stat", asked);
        return EFAILED;
    }
    put64(r->head + 8, (uint64_t)st.st_dev);
    put64(r->head + 16, st.st_ino);
    put32(r->head + 24, st.st_mode);
    put32(r->head + 28, st.st_nlink);
    put64(r->head + 32, (uint64_t)st.st_rdev);
    put64(r->head + 40, (uint64_t)st.st_size);
    put64(r->head + 48, (uint64_t)st.st_atime);
    put64(r->head + 64, (uint64_t)st.st_mtime);
    put64(r->head + 80, (uint64_t)st.st_ctime);
    return 0;
}
uint32_t files_call(unsigned method, unsigned count, const uint8_t *const in[], const uint32_t length[], struct reply *r, uint32_t room)
{
    static const struct {uint8_t method, buffers, head_in; uint16_t head_out;} shape[] = {
        {M_FFLUSH, 1, 4, 0}, {M_FCLOSE, 1, 4, 0}, {M_FREAD, 1, 8, 8}, {M_FSEEK, 1, 12, 0}, {M_FOPEN_ENV, 5, 16, 4},
        {M_OPENDIR, 2, 4, 8}, {M_CLOSEDIR, 1, 8, 0}, {M_READDIR, 1, 8, 0}, {M_STAT, 2, 8, 96},
    };
    const uint8_t *a = in[0];
    bool known = false;
    for (size_t i = 0; i < sizeof shape / sizeof *shape; i++) {
        if (shape[i].method != method) continue;
        if (count != shape[i].buffers || length[0] < shape[i].head_in) return EBADPARM;
        // The results keep their size on an error too. The DSP counts them before it looks at the code.
        r->head_length = shape[i].head_out;
        known = true;
    }
    if (!known) {
        if (method == M_MKDIR) files_refused++;
        note("files: method %u is not offered", method);
        return EUNSUPPORTED;
    }
    switch (method) {
    case M_FFLUSH:
        return 0;
    case M_FCLOSE:
        if (!valid(get32(a), false)) return EFAILED;
        drop(get32(a));
        return 0;
    case M_FREAD: {
        const uint32_t s = get32(a), want = get32(a + 4);
        if (want > room) {note("files: read of %u bytes is too large", want); r->head_length = 0; return ENOMEMORY;}
        r->has_data = true;
        if (!(r->data = calloc(1, want + 1))) return ENOMEMORY;
        r->data_length = want;
        if (!valid(s, false)) return EFAILED;
        uint32_t got = 0;
        while (got < want) {
            const ssize_t n = read(slots[s].fd, r->data + got, want - got);
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) return EFAILED;
            if (!n) break;
            got += (uint32_t)n;
        }
        put32(r->head, got);
        put32(r->head + 4, got < want);
        return 0;
    }
    case M_FSEEK: {
        const uint32_t s = get32(a), whence = get32(a + 8);
        static const int how[] = {SEEK_SET, SEEK_CUR, SEEK_END};
        if (!valid(s, false) || whence > 2) return EFAILED;
        return lseek(slots[s].fd, (int32_t)get32(a + 4), how[whence]) < 0 ? EFAILED : 0;
    }
    case M_FOPEN_ENV:
        return open_env(in, length, r);
    case M_OPENDIR: {
        char path[PATH_MAX];
        if (!terminated(in[1], length[1])) return EBADPARM;
        const int s = slot();
        DIR *d = s < 0 || !locate((const char *)in[1], path, sizeof path) ? NULL : opendir(path);
        if (!d) {
            files_missing++;
            note("files: no directory %s", (const char *)in[1]);
            return EFAILED;
        }
        slots[s].dir = d;
        slots[s].used = true;
        detail("files: list %s -> %d", (const char *)in[1], s);
        put64(r->head, (uint64_t)s);
        return 0;
    }
    case M_CLOSEDIR:
        if (!valid(get64(a), true)) return EFAILED;
        drop((uint32_t)get64(a));
        return 0;
    case M_READDIR: {
        // {u32 inode, char name[256], u32 end}: larger than head, so it travels as one block of its own.
        const uint64_t s = get64(a);
        r->head_length = 0;
        r->has_data = true;
        if (!(r->data = calloc(1, 264))) return ENOMEMORY;
        r->data_length = 264;
        if (!valid(s, true)) return EFAILED;
        struct dirent *e;
        while ((e = readdir(slots[s].dir)) && e->d_name[0] == '.') {}
        if (e) snprintf((char *)r->data + 4, 255, "%s", e->d_name);
        else put32(r->data + 260, 1);
        return 0;
    }
    case M_STAT:
        return terminated(in[1], length[1]) ? status((const char *)in[1], r) : EBADPARM;
    }
    return EUNSUPPORTED;
}
// Without the version file and a full registry the sensor core wedges until the DSP is restarted, which here
// means until the phone is. So look before the DSP does.
bool files_ready(char *why, size_t size)
{
    static const char *const need[] = {"registry/sns_reg_version", "sns_reg.conf", "soc0/soc_id"};
    char path[PATH_MAX];
    struct stat st;
    snprintf(path, sizeof path, "%s/%s", root, need[0]);
    char version[16] = {0};
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    const ssize_t n = fd < 0 ? -1 : read(fd, version, sizeof version - 1);
    if (fd >= 0) close(fd);
    if (n <= 8 || strncmp(version, "version=", 8)) {snprintf(why, size, "%s is missing or wrong", path); return false;}
    for (size_t i = 1; i < sizeof need / sizeof *need; i++) {
        snprintf(path, sizeof path, "%s/%s", root, need[i]);
        if (stat(path, &st) || !st.st_size) {snprintf(why, size, "%s is missing", path); return false;}
    }
    static const struct {const char *dir; unsigned least;} count[] = {{"registry/registry", 300}, {"config", 100}};
    for (size_t i = 0; i < 2; i++) {
        snprintf(path, sizeof path, "%s/%s", root, count[i].dir);
        DIR *d = opendir(path);
        unsigned found = 0;
        struct dirent *e;
        while (d && (e = readdir(d))) found += e->d_name[0] != '.';
        if (d) closedir(d);
        if (found < count[i].least) {snprintf(why, size, "%s holds %u files, expected at least %u", path, found, count[i].least); return false;}
    }
    return true;
}
