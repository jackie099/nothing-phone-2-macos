/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The functions of sheng_fpc_bridge.h, with which UniXNU's Touch ID daemon drives its sensor, for the Goodix sensor of the Phone (2).
 * What differs from the sensor they were made for:
 *   - It lies under the display. The touch screen says when a finger is there and the display lights it, so waiting shows a ring and
 *     taking a picture shows a disc. The light goes out after every picture, on every error and at the end of a session.
 *   - Its program stores the templates itself. We keep only their numbers, in the file "fingers".
 *   - Its program is loaded when it is first needed and stays. A sensor that lost its power needs it loaded anew.
 *   - Taking a picture for matching also compares it, because only that tells a bad picture from a wrong finger. A bad one is reported as
 *     a rejected picture, which the daemon does not count against its limit of five wrong fingers.
 * The daemon calls all this from one thread at a time, inside sheng_fpc_lock; only sheng_fpc_cancel may come from any other. */
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "goodix.h"
#include "pong_finger_screen.h"
#include "pong_goodix_bridge.h"
#include "sheng_fpc_bridge.h"

enum {SensorX = 540, SensorY = 2186, Radius = 130};         /* panel pixels */
enum {DarkMs = 250};                                        /* how often a dark panel is looked at */
enum {BadPictures = 5};                                     /* so many in a row count as one wrong finger, as in pong-fpd */
#define LIST "fingers"
#define CALIBRATION "mnt/vendor/persist/goodix/cali_data.so"

struct pong_finger_folders pong_finger_folders = {PONG_FINGER_HOME, PONG_FINGER_HOME "/firmware", PONG_FINGER_HOME "/fs", false};

static struct {
    struct goodix sensor;
    bool loaded, asked, matched;            /* asked: AUTHENTICATE was sent; matched: the last picture */
    int doing;                              /* 0, GoodixEnroll or GoodixMatch */
    unsigned bad;
    uint32_t group, finger;
    int64_t slept;
    atomic_bool cancelled;
} b;

static int64_t awake_ms(void) {return (int64_t)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000000);}
static int64_t slept_ms(void) {return (int64_t)(clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) / 1000000) - awake_ms();}

/* ---- the program ---- */
static int unload(void)                     /* always -1, with errno as it was */
{
    const int error = errno;
    pong_finger_light(PongLightOff);
    if (b.loaded) goodix_close(&b.sensor);
    b.loaded = b.asked = b.matched = false;
    errno = error;
    return -1;
}
static int load(void)
{
    char path[640];
    if (b.loaded) return 0;
    /* without it every picture is refused as too dark, which would be hard to understand */
    snprintf(path, sizeof path, "%s/%s", pong_finger_folders.files, CALIBRATION);
    if (access(path, R_OK)) {goodix_say("the sensor's calibration is missing: %s", path); return -1;}
    if (goodix_open(&b.sensor, pong_finger_folders.firmware, pong_finger_folders.files)) return -1;
    b.loaded = true;
    b.slept = slept_ms();
    const int r = goodix_init(&b.sensor);
    if (r > 0) errno = EIO;
    return r ? unload() : 0;
}
/* After a sleep of the phone the sensor may have lost its power. A picture without light tells, and the program is loaded again now
 * instead of at the first touch. */
static int look_after_sleep(void)
{
    if (!b.loaded || slept_ms() - b.slept < 500 || pong_finger_dark()) return 0;    /* dark: later */
    b.slept = slept_ms();
    b.asked = false;
    const int r = goodix_capture(&b.sensor, GoodixMatch);
    if (r >= 0 && r != GoodixSensorLost) return 0;
    goodix_say("the sensor lost its power in the sleep");
    errno = EIO;
    unload();
    return b.doing == GoodixEnroll ? -1 : load();           /* half an enrolment is gone with the old program */
}

/* ---- the numbers of the fingers, one per line ---- */
static int read_list(const sheng_fpc_client *c, uint32_t finger[SHENG_FPC_MAX_IDENTITIES])
{
    char text[128] = "", *at = text, *end;
    int n = 0;
    if (!c || c->fd < 0) {errno = ENODEV; return -1;}
    const int fd = openat(c->fd, LIST, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return errno == ENOENT ? 0 : -1;
    const ssize_t bytes = read(fd, text, sizeof text - 1);
    close(fd);
    if (bytes < 0) return -1;
    while (*at && n < (int)SHENG_FPC_MAX_IDENTITIES) {
        const unsigned long v = strtoul(at, &end, 16);
        if (end != at + 8 || *end != '\n') break;
        finger[n++] = (uint32_t)v;
        at = end + 1;
    }
    if (!*at) return n;
    goodix_say("the list of fingers is damaged");
    errno = EBADMSG;
    return -1;
}
static int write_list(const sheng_fpc_client *c, const uint32_t *finger, int n)
{
    const int fd = openat(c->fd, LIST ".new", O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    bool good = true;
    for (int i = 0; i < n; i++) good = dprintf(fd, "%08x\n", finger[i]) == 9 && good;
    good = !fsync(fd) && good;
    good = !close(fd) && good;
    if (good && !renameat(c->fd, LIST ".new", c->fd, LIST)) {fsync(c->fd); return 0;}
    unlinkat(c->fd, LIST ".new", 0);
    if (good) return -1;
    errno = EIO;
    return -1;
}
static int find(const uint32_t *finger, int n, uint32_t which)
{
    for (int i = 0; i < n; i++) if (finger[i] == which) return i;
    return -1;
}

/* ---- a session ---- */
int pong_finger_folders_ok(void)
{
    struct pong_finger_folders *f = &pong_finger_folders;
    return f->any_owner ? 0 : goodix_private(f->home) || goodix_private(f->firmware) || goodix_private(f->files) ? -1 : 0;
}
/* c->fd is our folder; /dev/pongtee has one opener at a time and is opened together with the program. The daemon's own path is of no use. */
int sheng_fpc_open(sheng_fpc_client *c, const char *db_path)
{
    (void)db_path;
    if (!c) return -1;
    memset(c, 0, sizeof *c);
    c->fd = c->lock_fd = -1;
    if (pong_finger_folders_ok()) return -1;
    c->fd = open(pong_finger_folders.home, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (c->fd < 0) return -1;
    strlcpy(c->db_path, pong_finger_folders.home, sizeof c->db_path);
    pong_finger_light_guard();
    return 0;
}
void sheng_fpc_close(sheng_fpc_client *c)
{
    if (!c) return;
    sheng_fpc_unlock(c);
    unload();
    if (c->fd >= 0) close(c->fd);
    c->fd = -1;
}
/* The kernel lets only one process at the sensor, so this only marks that a session runs. */
int sheng_fpc_lock(sheng_fpc_client *c)
{
    if (!c || c->fd < 0 || c->lock_fd >= 0) return -1;
    c->lock_fd = c->fd;
    c->ready = 0;
    atomic_store(&b.cancelled, false);
    return 0;
}
void sheng_fpc_unlock(sheng_fpc_client *c)
{
    if (!c) return;
    if (c->lock_fd >= 0) pong_finger_light(PongLightOff);
    if (b.doing && b.loaded && goodix_cancel(&b.sensor) < 0) unload();
    b.doing = 0;
    b.asked = b.matched = false;
    c->lock_fd = -1;
    c->ready = 0;
}
int sheng_fpc_cancel(sheng_fpc_client *c)       /* from any thread: ends the waiting; the rest is up to sheng_fpc_unlock */
{
    (void)c;
    atomic_store(&b.cancelled, true);
    return 0;
}
int sheng_fpc_prepare_sensor(sheng_fpc_client *c) {return c && c->fd >= 0 ? load() : -1;}
int sheng_fpc_ensure_ready(sheng_fpc_client *c)
{
    if (sheng_fpc_prepare_sensor(c)) return -1;
    c->ready = 1;
    return 0;
}

/* ---- the finger ---- */
int pong_finger_on_sensor(void)
{
    int x, y;
    const int r = pong_finger_touch(&x, &y);
    return r <= 0 ? r : (x - SensorX) * (x - SensorX) + (y - SensorY) * (y - SensorY) <= Radius * Radius;
}
int sheng_fpc_wait_finger_ex(sheng_fpc_client *c, unsigned timeout_ms, unsigned poll_ms, sheng_fpc_cancel_cb cancelled, void *cancel_ctx, int32_t *ta_status)
{
    if (!c || c->fd < 0) return -1;
    if (ta_status) *ta_status = 0;
    const int64_t end = awake_ms() + timeout_ms;
    for (bool ring = false;;) {
        if (atomic_load(&b.cancelled) || (cancelled && cancelled(cancel_ctx))) return 1;
        /* Only the power key wakes the phone, never a touch: while the panel is dark nobody looks at the glass. The daemon waits here for
         * as long as the screen is locked and dark, so this costs two sysctls each time and leaves the sensor alone. */
        const bool dark = pong_finger_dark();
        if (dark) {pong_finger_light(PongLightOff); ring = false;}
        else {
            if (!ring) {
                if (look_after_sleep()) return -1;
                pong_finger_light(PongLightRing);       /* only a hint where to press: without it, wait all the same */
                ring = true;
            }
            const int there = pong_finger_on_sensor();
            if (there < 0) {const int e = errno; pong_finger_light(PongLightOff); errno = e; return -1;}
            if (there) return 0;
        }
        const int64_t left = end - awake_ms(), step = dark ? DarkMs : poll_ms ? poll_ms : 25;
        if (left <= 0) return 1;
        usleep((useconds_t)(left < step ? left : step) * 1000);
    }
}
static int picture(void)                    /* as goodix_capture; -2: the finger was lifted, or the panel is dark; -3: no light */
{
    if (pong_finger_light(PongLightDisc)) {
        if (errno == EAGAIN) {usleep(100000); return -2;}
        goodix_say("no light for the finger: %s", strerror(errno));
        return -3;
    }
    usleep(PongFingerSettleMs * 1000);
    const int r = pong_finger_on_sensor() == 1 ? goodix_capture(&b.sensor, b.doing) : -2, e = errno;
    pong_finger_light(PongLightOff);
    errno = e;
    return r;
}
int sheng_fpc_capture_image(sheng_fpc_client *c, int32_t *ta_status)
{
    int r = GoodixSensorLost;
    if (!c || c->fd < 0) return -1;
    if (ta_status) *ta_status = 0;
    if (!b.doing) return 0;                 /* the daemon only wants to know that a finger is there */
    b.matched = false;
    for (int turn = 0; r == GoodixSensorLost; turn++) {
        if (turn) {
            goodix_say("the sensor lost its power");
            errno = EIO;
            unload();
            if (turn == 2 || b.doing == GoodixEnroll) return -1;
        }
        if (load()) return -1;
        if (b.doing == GoodixMatch && !b.asked) {
            if ((r = goodix_match_begin(&b.sensor))) {errno = r < 0 ? errno : EIO; return unload();}
            b.asked = true;
        }
        r = picture();
    }
    if (r == -1) return unload();
    if (r == -3) return -1;                 /* the program is fine */
    if (r == -2) {if (ta_status) *ta_status = PongFingerGone; return 2;}
    if (b.doing == GoodixMatch) {
        uint32_t finger[SHENG_FPC_MAX_IDENTITIES];
        if (!r && (r = goodix_match_step(&b.sensor, &b.finger)) < 0) return unload();
        if (!r) b.matched = find(finger, read_list(c, finger), b.finger) >= 0;      /* a finger we do not know is a wrong one */
        if (!r || r == GoodixNotMatch || ++b.bad >= BadPictures) {b.bad = 0; return 0;}
    }
    if (ta_status) *ta_status = r;
    return r ? 2 : 0;
}
int sheng_fpc_wait_touch_ex(sheng_fpc_client *c, unsigned timeout_ms, unsigned poll_ms, sheng_fpc_cancel_cb cancelled, void *cancel_ctx, int32_t *ta_status)
{
    int32_t status = 0;
    int r = sheng_fpc_wait_finger_ex(c, timeout_ms, poll_ms, cancelled, cancel_ctx, &status);
    if (!r) r = sheng_fpc_capture_image(c, &status);
    if (ta_status) *ta_status = status;
    return r == 2 && status == PongFingerGone ? 1 : r;      /* a brush over the glass is no try */
}
int sheng_fpc_wait_touch(sheng_fpc_client *c, unsigned timeout_ms, int32_t *ta_status)
{
    return sheng_fpc_wait_touch_ex(c, timeout_ms, 25, NULL, NULL, ta_status);
}
int sheng_fpc_check_lost(sheng_fpc_client *c, int *lost, int32_t *ta_status)
{
    if (lost) *lost = 0;
    if (!c || c->fd < 0) return -1;
    const int there = pong_finger_on_sensor();
    if (there < 0) return -1;
    if (ta_status) *ta_status = !there;
    if (lost) *lost = !there;
    return 0;
}
int sheng_fpc_wait_release(sheng_fpc_client *c, unsigned max_ms)
{
    const int64_t end = awake_ms() + max_ms;
    do {
        int lost = 0;
        if (!sheng_fpc_check_lost(c, &lost, NULL) && lost) return 0;
        usleep(50000);
    } while (awake_ms() < end);
    return 1;
}

/* ---- enrolling ---- */
int sheng_fpc_prepare_enroll(sheng_fpc_client *c, int32_t *ta_status)
{
    uint32_t finger[SHENG_FPC_MAX_IDENTITIES];
    const int n = read_list(c, finger);
    if (n < 0) return -1;
    if (n == SHENG_FPC_MAX_IDENTITIES) {errno = ENOSPC; return -1;}
    if (sheng_fpc_ensure_ready(c) || look_after_sleep()) return -1;
    b.doing = GoodixEnroll;
    const int r = goodix_enroll_begin(&b.sensor);
    if (r < 0) return unload();
    if (ta_status) *ta_status = r;
    return 0;
}
/* The daemon counts from SHENG_FPC_ENROLL_STEPS down to 0 and wants to see every good picture as progress, so our 20 are stretched. Its
 * numbers for a refused one: -2 the picture is dirty, -1 anything else. */
int sheng_fpc_enroll_step(sheng_fpc_client *c, uint32_t *remaining, int32_t *ta_status)
{
    uint32_t left = GoodixStages;
    if (!c || c->fd < 0 || !b.loaded) return -1;
    const int r = goodix_enroll_step(&b.sensor, &left, &b.group, &b.finger);
    if (r < 0) return unload();
    if (r == GoodixDuplicateFinger) {goodix_say("this finger is enrolled already"); errno = EEXIST; return -1;}
    if (!r) pong_finger_tick();
    if (ta_status) *ta_status = !r ? 0 : r == GoodixDirty ? -2 : -1;
    if (remaining) *remaining = (left < GoodixStages ? left : GoodixStages) * SHENG_FPC_ENROLL_STEPS / GoodixStages;
    return 0;
}
int sheng_fpc_end_enroll(sheng_fpc_client *c, uint32_t *fid, int32_t *ta_status)
{
    uint32_t finger[SHENG_FPC_MAX_IDENTITIES];
    int n = read_list(c, finger);
    if (n < 0 || n == SHENG_FPC_MAX_IDENTITIES || !b.loaded) return -1;
    const int r = goodix_enroll_save(&b.sensor, b.group, b.finger);
    if (r < 0) {goodix_say("finger 0x%08x may be stored without being listed; \"pong-finger delete\" removes it", b.finger); return unload();}
    if (ta_status) *ta_status = r;
    if (r) return -2;
    finger[n++] = b.finger;
    if (write_list(c, finger, n)) {         /* a template that nobody knows of must not stay */
        const int e = errno;
        if (goodix_remove(&b.sensor, b.finger) < 0) unload();
        errno = e;
        return -1;
    }
    if (fid) *fid = b.finger;
    return 0;
}

/* ---- matching ---- */
int sheng_fpc_begin_identify(sheng_fpc_client *c, uint32_t *enrolled_count, int32_t *ta_status)
{
    uint32_t finger[SHENG_FPC_MAX_IDENTITIES];
    const int n = read_list(c, finger);
    if (n < 0) return -1;
    if (enrolled_count) *enrolled_count = (uint32_t)n;
    if (!n) return -2;
    if (sheng_fpc_ensure_ready(c)) return -1;
    b.doing = GoodixMatch;
    b.bad = 0;
    const int r = goodix_match_begin(&b.sensor);
    if (ta_status) *ta_status = r;
    if (r) {errno = r < 0 ? errno : EIO; return unload();}
    b.asked = true;
    return 0;
}
int sheng_fpc_identify(sheng_fpc_client *c, uint32_t *matched_fid, uint32_t *matched, int32_t *ta_status)
{
    if (!c || c->fd < 0 || b.doing != GoodixMatch) return -1;
    if (ta_status) *ta_status = 0;
    if (b.matched) pong_finger_tick();
    if (matched) *matched = b.matched;
    if (matched_fid) *matched_fid = b.matched ? b.finger : 0;
    return 0;
}
/* After a match the stock service tells the program so. It may improve the template then, and stores that by itself. */
int sheng_fpc_identify_update(sheng_fpc_client *c, int *updated)
{
    if (updated) *updated = 0;
    if (!c || c->fd < 0) return -1;
    if (!b.matched || !b.loaded) return 0;
    b.matched = b.asked = false;            /* the next picture needs a new AUTHENTICATE */
    return goodix_match_done(&b.sensor) < 0 ? unload() : 0;
}

/* What a match may open is the decision of the phone's owner, and it has not been made. Until then a match opens nothing: no unlocked
 * session, no authorisation for a program that asks for Touch ID. Do not fill these in without that decision. */
int sheng_fpc_arm_bio_unlock(sheng_fpc_client *c)
{
    (void)c;
    errno = ENOTSUP;
    return -1;
}
int sheng_fpc_add_acm_match(sheng_fpc_client *c, const sheng_fpc_acm_match *match)
{
    (void)c; (void)match;
    errno = ENOTSUP;
    return -1;
}

/* ---- the list ---- */
int sheng_fpc_list(sheng_fpc_client *c, sheng_fpc_fid *out, uint32_t max, uint32_t *count, int32_t *ta_status)
{
    uint32_t finger[SHENG_FPC_MAX_IDENTITIES];
    if (count) *count = 0;
    const int n = read_list(c, finger);     /* the sensor can stay off for this */
    if (n < 0) return -1;
    for (uint32_t i = 0; i < (uint32_t)n && i < max; i++) out[i] = (sheng_fpc_fid){finger[i], 0};
    if (count) *count = (uint32_t)n;
    if (ta_status) *ta_status = 0;
    return 0;
}
int sheng_fpc_delete(sheng_fpc_client *c, uint32_t fid, int32_t *ta_status)
{
    uint32_t finger[SHENG_FPC_MAX_IDENTITIES];
    int n = read_list(c, finger);
    if (n < 0) return -1;
    if (!fid) {errno = EINVAL; return -2;}  /* to Android's fingerprint services 0 means all of them */
    const int at = find(finger, n, fid);    /* one that is not listed may still be stored */
    if (sheng_fpc_ensure_ready(c)) return -1;
    const int r = goodix_remove(&b.sensor, fid);
    if (r < 0) return unload();
    if (ta_status) *ta_status = r;
    if (r && (at < 0 || r != GoodixNoSuchFinger)) {errno = EIO; return -2;}
    if (at < 0) return 0;
    finger[at] = finger[--n];
    return write_list(c, finger, n);
}
int sheng_fpc_save_db(sheng_fpc_client *c) {(void)c; return 0;}     /* the program has saved already */
