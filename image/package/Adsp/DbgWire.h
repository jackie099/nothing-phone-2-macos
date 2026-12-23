/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef PONG_DBG_WIRE
#define PONG_DBG_WIRE
#include <stdint.h>
#include <stddef.h>
#include <sys/errno.h>
enum { DBG_BYTES=4096, DBG_STEPS=16, DBG_WORDS=1024, DBG_MAGIC=0x31474244 };
typedef struct {
    uint32_t start_us, end_us, error, first, words;
} DbgResult;
typedef struct {
    uint32_t magic, steps, used, error;
    DbgResult step[DBG_STEPS];
    uint32_t data[DBG_WORDS];
} DbgReply;
static inline int dbg_gate(int rootOK, int enabled, int buffersOK, size_t n) {
    if(!rootOK || !enabled)return EPERM;
    return buffersOK && n && n<=DBG_BYTES ? 0 : EINVAL;
}
#endif
