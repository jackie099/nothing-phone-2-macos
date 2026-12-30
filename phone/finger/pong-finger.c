/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The fingerprint sensor from the command line, as root. Every step is printed with its time and result; pictures and templates never are.
 *   load      load the secure program and unload it        detect    ask it for the sensor, answers in hex words
 *   init      all steps before the first finger            capture   one picture (--now: without a finger)
 *   enroll    a new finger                                 match     try a finger until it matches or the time is up
 *   list      the numbers of the enrolled fingers          delete N  forget one
 * The last five go through the same functions as the Touch ID daemon. Only one process can have the sensor: stop the daemon first. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "goodix.h"
#include "pong_finger_screen.h"
#include "pong_goodix_bridge.h"
#include "sheng_fpc_bridge.h"

static sheng_fpc_client gClient;
static double gEnd;

static double now(void) {return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;}
static int failed(const char *what)
{
    fprintf(stderr, "%s: %s%s\n", what, strerror(errno), errno == EBUSY ? ". Is the Touch ID daemon running?" : "");
    return 1;
}
static void show(const char *name, int error, const uint8_t *answer, uint32_t bytes)
{
    printf("             %s 0x%x:", name, error);
    for (uint32_t at = 0; at < bytes; at += 4) printf(" %x", goodix_word(answer, at));
    putchar('\n');
}
static int sensor(const char *what, bool now_already)
{
    static struct goodix g;
    int r = 0;
    if (goodix_open(&g, pong_finger_folders.firmware, pong_finger_folders.files)) return 1;
    if (!strcmp(what, "detect")) r = goodix_detect(&g, show);
    else if (strcmp(what, "load")) r = goodix_init(&g);
    if (!r && !strcmp(what, "capture")) {
        pong_finger_light_guard();
        if (!now_already) {
            pong_finger_light(PongLightRing);
            printf("put a finger on the ring\n");
            while ((r = pong_finger_on_sensor()) == 0 && now() < gEnd) usleep(25000);
            r = r == 1 ? 0 : -1;
        }
        if (!r) {
            if (pong_finger_light(PongLightDisc)) r = -failed("light");
            else {usleep(PongFingerSettleMs * 1000); r = goodix_capture(&g, GoodixMatch);}
        }
        pong_finger_light(PongLightOff);
    }
    goodix_close(&g);
    printf("%s: %s\n", what, r ? "FAILED" : "ok");
    return r != 0;
}
static int enroll(void)
{
    int32_t status = 0;
    uint32_t left = SHENG_FPC_ENROLL_STEPS, finger = 0;
    if (sheng_fpc_prepare_enroll(&gClient, &status) || status) return failed("enroll");
    printf("press the ring and lift, again and again, a little beside the last place each time\n");
    while (now() < gEnd) {
        const int r = sheng_fpc_wait_touch(&gClient, 500, &status);
        if (r < 0) return failed("sensor");
        if (r == 1) continue;
        if (!r) {
            uint32_t next = left;
            if (sheng_fpc_enroll_step(&gClient, &next, &status)) return failed("enroll");
            if (!status) left = next;
            printf("%s, %u of %u left\n", status ? "again" : "good", left, SHENG_FPC_ENROLL_STEPS);
            if (!left) {
                if (sheng_fpc_end_enroll(&gClient, &finger, &status)) return failed("save");
                printf("enrolled: 0x%08x\n", finger);
                return 0;
            }
        } else printf("bad picture 0x%x\n", status);
        while (sheng_fpc_wait_release(&gClient, 250) && now() < gEnd);
    }
    printf("time is up\n");
    return 1;
}
static int match(void)
{
    int32_t status = 0;
    uint32_t count = 0, finger = 0, matched = 0;
    const int r = sheng_fpc_begin_identify(&gClient, &count, &status);
    if (r == -2) {fprintf(stderr, "no finger is enrolled\n"); return 1;}
    if (r) return failed("match");
    printf("put a finger on the ring (%u enrolled)\n", count);
    while (now() < gEnd) {
        const int touch = sheng_fpc_wait_touch(&gClient, 500, &status);
        if (touch < 0) return failed("sensor");
        if (touch == 1) continue;
        if (touch == 2) printf("bad picture 0x%x\n", status);
        else {
            if (sheng_fpc_identify(&gClient, &finger, &matched, &status)) return failed("match");
            if (matched) {
                printf("match: 0x%08x\n", finger);
                return sheng_fpc_identify_update(&gClient, NULL) ? failed("update") : 0;
            }
            printf("no match\n");
        }
        while (sheng_fpc_wait_release(&gClient, 250) && now() < gEnd);
    }
    printf("time is up\n");
    return 1;
}
static int list(void)
{
    sheng_fpc_fid finger[SHENG_FPC_MAX_IDENTITIES];
    uint32_t count = 0;
    if (sheng_fpc_list(&gClient, finger, SHENG_FPC_MAX_IDENTITIES, &count, NULL)) return failed("list");
    for (uint32_t i = 0; i < count; i++) printf("0x%08x\n", finger[i].fid);
    printf("%u of %u\n", count, SHENG_FPC_MAX_IDENTITIES);
    return 0;
}
static int forget(const char *which)
{
    char *end;
    int32_t status = 0;
    const unsigned long finger = strtoul(which, &end, 0);
    if (end == which || *end || finger > UINT32_MAX) {fprintf(stderr, "delete: a number from list\n"); return 2;}
    if (sheng_fpc_delete(&gClient, (uint32_t)finger, &status)) {fprintf(stderr, "delete: %s, 0x%x\n", strerror(errno), status); return 1;}
    printf("deleted\n");
    return 0;
}
static int usage(void)
{
    fprintf(stderr, "pong-finger [--home DIR] [--firmware DIR] [--files DIR] [--screen PROGRAM] [--any-owner] [--seconds N] [--now]\n"
        "            load | detect | init | capture | enroll | match | list | delete NUMBER\n");
    return 2;
}
int main(int argc, char **argv)
{
    struct pong_finger_folders *f = &pong_finger_folders;
    const char *firmware = NULL, *files = NULL;
    double seconds = 60;
    bool now_already = false;
    int i = 1;
    for (; i < argc && !strncmp(argv[i], "--", 2); i++) {
        if (!strcmp(argv[i], "--any-owner")) f->any_owner = true;
        else if (!strcmp(argv[i], "--now")) now_already = true;
        else if (i + 1 == argc) return usage();
        else if (!strcmp(argv[i], "--home")) strlcpy(f->home, argv[++i], sizeof f->home);
        else if (!strcmp(argv[i], "--firmware")) firmware = argv[++i];
        else if (!strcmp(argv[i], "--files")) files = argv[++i];
        else if (!strcmp(argv[i], "--screen")) pong_finger_screen_program = argv[++i];
        else if (!strcmp(argv[i], "--seconds")) seconds = atof(argv[++i]);
        else return usage();
    }
    if (i == argc) return usage();
    const char *what = argv[i++], *which = i < argc ? argv[i++] : NULL;
    if (i < argc || !strcmp(what, "delete") != (which != NULL)) return usage();
    if (firmware) strlcpy(f->firmware, firmware, sizeof f->firmware); else snprintf(f->firmware, sizeof f->firmware, "%.500s/firmware", f->home);
    if (files) strlcpy(f->files, files, sizeof f->files); else snprintf(f->files, sizeof f->files, "%.500s/fs", f->home);
    goodix_talk = 1;
    gEnd = now() + seconds;
    static const char *const direct[] = {"load", "detect", "init", "capture"};
    for (unsigned k = 0; k < 4; k++) if (!strcmp(what, direct[k])) return pong_finger_folders_ok() ? 1 : sensor(what, now_already);
    int (*const go)(void) = !strcmp(what, "enroll") ? enroll : !strcmp(what, "match") ? match : !strcmp(what, "list") ? list : NULL;
    if (!go && !which) return usage();
    if (sheng_fpc_open(&gClient, NULL)) return failed(f->home);
    sheng_fpc_lock(&gClient);
    const int r = go ? go() : forget(which);
    sheng_fpc_close(&gClient);
    return r;
}
