// SPDX-License-Identifier: BSD-2-Clause-Patent
// pong-sensord: the user side of the sensor DSP (SLPI) on the Nothing Phone (2) under macOS.
// The kernel moves GLINK packets and owns the shared memory. Everything the sensors need is here:
//   rpc.c    FastRPC: attach to the sensors domain, run its listener
//   files.c  the read-only files that listener asks for (registry, configuration, libraries)
//   ssc.c    QRTR, QMI service 400 and the protobuf messages of the sensor core
//   orient.h which way up the phone is
//   main.c   the loop, the sysctls, the rotation helper and the light for macOS
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum {ROUTER, RPC};
#define ARENA_IOVA 0x90000000u
#define ARENA_BYTES (4u << 20)
#define ARENA_CALL (1u << 20)          // the first MiB carries one call at a time, the rest is lent to the DSP

static inline uint16_t get16(const void *p) {uint16_t v; memcpy(&v, p, 2); return v;}
static inline uint32_t get32(const void *p) {uint32_t v; memcpy(&v, p, 4); return v;}
static inline uint64_t get64(const void *p) {uint64_t v; memcpy(&v, p, 8); return v;}
static inline void put16(void *p, uint16_t v) {memcpy(p, &v, 2);}
static inline void put32(void *p, uint32_t v) {memcpy(p, &v, 4);}
static inline void put64(void *p, uint64_t v) {memcpy(p, &v, 8);}

// main.c
void note(const char *format, ...) __attribute__((format(printf, 1, 2)));
void detail(const char *format, ...) __attribute__((format(printf, 1, 2)));   // only with -v
bool send_packet(unsigned channel, const void *data, size_t length);
bool arena_read(uint32_t at, void *to, size_t length);
bool arena_write(uint32_t at, const void *from, size_t length);
uint64_t now_ms(void);

// rpc.c
void rpc_start(uint32_t client);
void rpc_receive(const uint8_t *data, size_t length);
void rpc_stop(void);
void rpc_release(uint32_t client);
const char *rpc_phase(void);
bool rpc_failed(void);
bool rpc_serving(void);
extern unsigned rpc_calls;

// files.c
struct reply {
    uint8_t head[256];                 // the packed fixed-size results
    uint32_t head_length;
    uint8_t *data;                     // the one variable-size result
    uint32_t data_length;
    bool has_data;
};
void files_root(const char *path);
bool files_ready(char *why, size_t size);
// One apps_std call. in[0] holds the fixed-size arguments, the others one buffer each.
uint32_t files_call(unsigned method, unsigned count, const uint8_t *const in[], const uint32_t length[],
                    struct reply *r, uint32_t room);
extern unsigned files_opened, files_missing, files_refused;

// ssc.c
enum {MODE_LIST = 1, MODE_ACCEL = 2, MODE_ROTATE = 4, MODE_LIGHT = 8, MODE_NEAR = 16, MODE_BRIGHT = 32};
enum {VALUES = 8};
struct sample {float v[VALUES]; unsigned count, accuracy; uint64_t at;};
extern struct sample ssc_accel, ssc_light, ssc_near, ssc_colour;
void ssc_start(uint32_t port, uint32_t old_port, uint32_t saved_node, uint32_t saved_port);
void ssc_receive(const uint8_t *data, size_t length);
void ssc_tick(unsigned mode);
void ssc_stop(void);
bool ssc_service(uint32_t *node, uint32_t *port);
void ssc_status(char *out, size_t size);
size_t ssc_list(char *out, size_t size);          // one line per sensor
extern void (*ssc_on_accel)(void);
