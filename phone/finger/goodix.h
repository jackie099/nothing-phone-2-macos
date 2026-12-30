/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The Goodix fingerprint sensor of the Nothing Phone (2). Its driver and its matcher are Nothing's signed program "goodixfp64" in the
 * secure world. This is the client for it, over /dev/pongtee: it loads the program, sends it commands and keeps its files. The commands,
 * their order and their lengths are those of our Linux client (tools/pong-goodix-qtee.py, tools/pong-fpd/pong-fpd).
 * One thread uses a struct goodix; the thread that serves files is inside. No picture and no template passes through here in the open:
 * the picture is never fetched, and the templates come out of the secure world only as files. */
#ifndef GOODIX_H
#define GOODIX_H
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {                                      /* the program's own error numbers, as far as we act on them */
    GoodixNotMatch = 0x3f0, GoodixGeneric = 0x3f4, GoodixDirty = 0x3f6, GoodixDuplicateFinger = 0x3f7, GoodixSensorLost = 0x404,
    GoodixNoSuchFinger = 0x419,
};
enum {GoodixEnroll = 1, GoodixMatch = 2};   /* what a picture is for */
enum {GoodixStages = 20};                   /* good pictures that one finger needs */

/* ---- goodix_files.c: the files of the secure program, all of them below one folder ---- */
enum {GoodixFs = 10, GoodixGpFile = 0x7000, GoodixFsBytes = 0x10000, GoodixGpFileBytes = 0x7e000, GoodixRequestHead = 0x110};
struct goodix_files {int root, handle[16];};
int goodix_files_open(struct goodix_files *f, const char *root);
void goodix_files_close(struct goodix_files *f);
/* A request lies in a listener's memory. How much of it has to be read, from what its first GoodixRequestHead bytes say; */
uint32_t goodix_files_request(uint32_t listener, const uint8_t *memory);
/* serves it in place; returns how much of the memory changed, from its start. */
uint32_t goodix_files_serve(struct goodix_files *f, uint32_t listener, uint8_t *memory);

/* ---- goodix.c ---- */
enum {GoodixListeners = 4};
struct goodix {
    int device, qtee;                       /* qtee: what the secure world itself said to the last call, 0 = passed on */
    uint32_t app, command, carveout, carveout_bytes, sequence;
    uint8_t *answer, *request;              /* the last command with its answer; a listener's request */
    uint32_t listener[GoodixListeners];     /* their memory */
    struct goodix_files files;
    pthread_t server;
    pthread_mutex_t lock;
    pthread_cond_t wake;
    bool serving, calling, stop;
};
struct goodix_field {uint32_t at, bytes; const void *data;};
#define GOODIX_U8(at, value) {(at), 1, &(const uint8_t){(uint8_t)(value)}}
#define GOODIX_U32(at, value) {(at), 4, &(const uint32_t){(uint32_t)(value)}}

extern int goodix_talk;                     /* 1: every step with its result and time on stdout */
void goodix_say(const char *format, ...) __attribute__((format(printf, 1, 2)));     /* the system log, and stderr when talking */

/* 0 if the folder is root's and closed to everybody else. The program's files and the templates only live in such folders. */
int goodix_private(const char *folder);
/* The assembled program, to be freed; NULL with errno. */
uint8_t *goodix_image(const char *firmware, uint32_t *bytes);

/* All below: 0 done, above 0 one of the program's error numbers, -1 the call did not get through (errno). After -1 only goodix_close and
 * a new goodix_open help, and the same goes for GoodixSensorLost: the sensor lost its power, and only a freshly loaded program finds it. */
int goodix_open(struct goodix *g, const char *firmware, const char *files);     /* sensor on, program loaded. Needs no goodix_close if it fails */
void goodix_close(struct goodix *g);        /* program gone, sensor off */
/* One command. `answer` bytes of it come back in g->answer. */
int goodix_call(struct goodix *g, uint32_t target, uint32_t command, uint32_t length, uint32_t answer, const struct goodix_field *field, unsigned fields);
int goodix_detect(struct goodix *g, void (*show)(const char *name, int error, const uint8_t *answer, uint32_t bytes));  /* is the sensor there? */
int goodix_init(struct goodix *g);          /* all that comes before the first finger */
int goodix_capture(struct goodix *g, int what);     /* the finger is on the glass and the disc is lit */
int goodix_cancel(struct goodix *g);        /* ends enrolling or matching */

int goodix_enroll_begin(struct goodix *g);
int goodix_enroll_step(struct goodix *g, uint32_t *remaining, uint32_t *group, uint32_t *finger);   /* after each good picture */
int goodix_enroll_save(struct goodix *g, uint32_t group, uint32_t finger);                          /* when nothing remains */
int goodix_match_begin(struct goodix *g);
int goodix_match_step(struct goodix *g, uint32_t *finger);                  /* after each good picture; 0: it is this finger */
int goodix_match_done(struct goodix *g);                                    /* after a match */
int goodix_remove(struct goodix *g, uint32_t finger);

static inline uint32_t goodix_word(const uint8_t *from, uint32_t at)
{
    uint32_t v;
    __builtin_memcpy(&v, from + at, 4);
    return v;
}
#endif
