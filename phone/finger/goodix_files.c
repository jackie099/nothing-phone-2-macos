/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The secure program keeps its files (the sensor's calibration, the templates) with us. It asks through two of Qualcomm's services, whose
 * requests and answers are those of gp_file() and fs_listener() in tools/pong-goodix-qtee.py. It names absolute paths of Android; all of
 * them are looked up below one folder. The program is Nothing's, not ours, so it gets nothing else: no "..", no way through a link, and
 * the file numbers it holds are ours and not the process's.
 * GPFILE  +0 0 read, 1 write, 2 remove, 12 hello; +4 path; +0x104 offset; +0x108 length; +0x110 data to write.
 *         Answer: +4 error, +8 count, +0xc data that was read.
 * FS      +0 command, +4 path or file number, the rest per command. Answer: +4 result, -1 = failed; +8 data that was read. */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "goodix.h"

enum {PathAt = 4, PathBytes = 0x100, OffsetAt = 0x104, LengthAt = 0x108, WriteAt = 0x110, ReadAt = 0xc, FsData = 8, FsCount = 0x4e28, FsChunk = 20000};
enum {FsOpen = 0x202, FsFcntl = 0x205, FsCreate = 0x206, FsRead = 0x207, FsWrite = 0x208, FsClose = 0x209, FsSeek = 0x20a, FsRemove = 0x20c, FsSync = 0x216};
enum {Handles = 16, FirstHandle = 3};

static void put(uint8_t *memory, uint32_t at, uint32_t v) {memcpy(memory + at, &v, 4);}
static uint32_t smaller(uint32_t a, uint32_t b) {return a < b ? a : b;}

int goodix_files_open(struct goodix_files *f, const char *root)
{
    for (unsigned i = 0; i < Handles; i++) f->handle[i] = -1;
    f->root = open(root, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    return f->root < 0 ? -1 : 0;
}
void goodix_files_close(struct goodix_files *f)
{
    for (unsigned i = 0; i < Handles; i++) if (f->handle[i] >= 0) close(f->handle[i]);
    if (f->root >= 0) close(f->root);
    f->root = -1;
}

/* Opens the folder that a request's path lies in and leaves the last part of the path in `name`. Each step starts at the folder before it
 * and refuses links, so the walk cannot leave the root. */
static int folder_of(const struct goodix_files *f, const uint8_t *memory, bool make, char name[PathBytes + 1])
{
    char path[PathBytes + 1], *rest = path;
    memcpy(path, memory + PathAt, PathBytes);
    path[PathBytes] = 0;
    name[0] = 0;
    if (strstr(path, "..")) {errno = EINVAL; return -1;}
    int folder = fcntl(f->root, F_DUPFD_CLOEXEC, 0);
    for (char *part; folder >= 0 && (part = strsep(&rest, "/"));) {
        if (!*part || !strcmp(part, ".")) continue;
        if (name[0]) {                      /* one more part follows, so the one before is a folder */
            if (make && mkdirat(folder, name, 0700) && errno != EEXIST) {const int e = errno; close(folder); errno = e; return -1;}
            const int next = openat(folder, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC), e = errno;
            close(folder);
            folder = next;
            errno = e;
        }
        strlcpy(name, part, PathBytes + 1);
    }
    if (folder >= 0 && !name[0]) {close(folder); errno = EINVAL; return -1;}        /* the root itself */
    return folder;
}
static int open_file(const struct goodix_files *f, const uint8_t *memory, int flags)
{
    char name[PathBytes + 1];
    const int folder = folder_of(f, memory, flags & O_CREAT, name);
    if (folder < 0) return -1;
    const int fd = openat(folder, name, flags | O_NOFOLLOW | O_CLOEXEC, 0600), e = errno;
    close(folder);
    errno = e;
    return fd;
}
static int remove_file(const struct goodix_files *f, const uint8_t *memory)
{
    char name[PathBytes + 1];
    const int folder = folder_of(f, memory, false, name);
    if (folder < 0) return -1;
    const int r = unlinkat(folder, name, 0), e = errno;
    close(folder);
    errno = e;
    return r;
}

/* ---- GPFILE ---- */
static uint32_t gp_answer(uint8_t *memory, int error, uint32_t count)
{
    /* the numbers up to 34 are the same on Linux, which is what the program expects */
    put(memory, 4, error <= 34 ? (uint32_t)error : error == ELOOP ? 40 : EIO);
    put(memory, 8, count);
    return 12;
}
static uint32_t gp_file(const struct goodix_files *f, uint8_t *memory)
{
    const uint32_t op = goodix_word(memory, 0), length = goodix_word(memory, LengthAt);
    const int32_t offset = (int32_t)goodix_word(memory, OffsetAt);
    uint32_t done = 0;
    ssize_t n = 0;
    if (op == 12) {put(memory, 4, 2); put(memory, 8, 0); return 12;}
    if ((op & 3) == 3) return gp_answer(memory, EINVAL, 0);
    if ((op & 3) == 2) return gp_answer(memory, remove_file(f, memory) ? errno : 0, 0);
    const bool writes = op & 1;
    const int fd = open_file(f, memory, writes ? O_RDWR | O_CREAT : O_RDONLY);
    if (fd < 0) return gp_answer(memory, errno, 0);
    uint8_t *data = memory + (writes ? WriteAt : ReadAt);
    const uint32_t bytes = smaller(length, GoodixGpFileBytes - (writes ? WriteAt : ReadAt));
    while (done < bytes) {
        const off_t at = (off_t)(offset > 0 ? offset : 0) + done;
        n = writes ? pwrite(fd, data + done, bytes - done, at) : pread(fd, data + done, bytes - done, at);
        if (n <= 0) break;
        done += (uint32_t)n;
    }
    const int error = n < 0 ? errno : 0;
    close(fd);
    if (error) return gp_answer(memory, error, 0);
    gp_answer(memory, 0, done);
    return writes ? 12 : ReadAt + done;
}

/* ---- FS ---- */
static int linux_flags(uint32_t flags)
{
    static const struct {uint32_t theirs; int ours;} bit[] = {{0x40, O_CREAT}, {0x80, O_EXCL}, {0x200, O_TRUNC}, {0x400, O_APPEND}};
    int r = flags & O_ACCMODE;
    for (unsigned i = 0; i < sizeof bit / sizeof *bit; i++) if (flags & bit[i].theirs) r |= bit[i].ours;
    return r;
}
static uint32_t fs_answer(uint8_t *memory, int64_t result)
{
    put(memory, 4, result < 0 || result > INT_MAX ? ~0u : (uint32_t)result);
    return 8;
}
static uint32_t fs(struct goodix_files *f, uint8_t *memory)
{
    const uint32_t op = goodix_word(memory, 0), index = goodix_word(memory, 4) - FirstHandle, whence = goodix_word(memory, 12);
    const int fd = index < Handles ? f->handle[index] : -1;     /* only of use to the commands that name an open file */
    switch (op) {
    case FsOpen: case FsCreate: {
        unsigned i = 0;
        while (i < Handles && f->handle[i] >= 0) i++;
        if (i == Handles) return fs_answer(memory, -1);
        f->handle[i] = open_file(f, memory, op == FsCreate ? O_WRONLY | O_CREAT | O_TRUNC : linux_flags(goodix_word(memory, 260)));
        return fs_answer(memory, f->handle[i] < 0 ? -1 : (int)i + FirstHandle);
    }
    case FsClose:
        if (fd < 0) return fs_answer(memory, -1);
        f->handle[index] = -1;
        return fs_answer(memory, close(fd));
    case FsSeek: return fs_answer(memory, whence > SEEK_END ? -1 : lseek(fd, (int32_t)goodix_word(memory, 8), (int)whence));
    case FsRead: {
        const ssize_t n = read(fd, memory + FsData, smaller(goodix_word(memory, 8), FsChunk));
        fs_answer(memory, n);
        return FsData + (n > 0 ? (uint32_t)n : 0);
    }
    case FsWrite: return fs_answer(memory, write(fd, memory + FsData, smaller(goodix_word(memory, FsCount), FsChunk)));
    case FsSync: return fs_answer(memory, fsync(fd));
    case FsFcntl: return fs_answer(memory, 0);
    case FsRemove: return fs_answer(memory, remove_file(f, memory));
    }
    return fs_answer(memory, -1);           /* 0x20e and 0x21c exist too; the Linux client refuses them and the program goes on */
}

uint32_t goodix_files_request(uint32_t listener, const uint8_t *memory)
{
    const uint32_t op = goodix_word(memory, 0);
    if (listener == GoodixFs && op == FsWrite) return FsCount + 4;
    if (listener == GoodixGpFile && (op & 3) == 1) return WriteAt + smaller(goodix_word(memory, LengthAt), GoodixGpFileBytes - WriteAt);
    return GoodixRequestHead;
}
uint32_t goodix_files_serve(struct goodix_files *f, uint32_t listener, uint8_t *memory)
{
    return listener == GoodixFs ? fs(f, memory) : listener == GoodixGpFile ? gp_file(f, memory) : 0;
}
