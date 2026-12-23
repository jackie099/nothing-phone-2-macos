/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Whole frames in a byte ring: {u16 channel, u16 zero, u32 length} then the data, padded to 4. The owner holds the lock. */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
struct slpi_frame {uint16_t channel, zero; uint32_t length;};
struct slpi_ring {uint8_t *data; uint32_t size, head, used, dropped;};
static inline uint32_t slpi_frame_bytes(uint32_t n) {return (uint32_t)sizeof(struct slpi_frame)+((n+3u)&~3u);}
static inline void slpi_ring_in(struct slpi_ring *r,const void *p,uint32_t n)
{
    uint32_t at=(r->head+r->used)%r->size,first=n<r->size-at?n:r->size-at;
    memcpy(r->data+at,p,first);
    memcpy(r->data,(const uint8_t *)p+first,n-first);
    r->used+=n;
}
static inline void slpi_ring_look(const struct slpi_ring *r,uint32_t skip,void *p,uint32_t n)
{
    uint32_t at=(r->head+skip)%r->size,first=n<r->size-at?n:r->size-at;
    memcpy(p,r->data+at,first);
    memcpy((uint8_t *)p+first,r->data,n-first);
}
static inline bool slpi_ring_put(struct slpi_ring *r,uint16_t channel,const void *p,uint32_t n)
{
    static const uint8_t pad[4]={0};
    struct slpi_frame f={channel,0,n};
    if (!r->data || n>r->size || slpi_frame_bytes(n)>r->size-r->used) {r->dropped++;return false;}
    slpi_ring_in(r,&f,sizeof f);
    slpi_ring_in(r,p,n);
    slpi_ring_in(r,pad,(4u-(n&3u))&3u);
    return true;
}
/* Copies the frame at the head without removing it. False when the ring is empty. */
static inline bool slpi_ring_peek(const struct slpi_ring *r,struct slpi_frame *f)
{
    if (r->used<sizeof *f) return false;
    slpi_ring_look(r,0,f,sizeof *f);
    return true;
}
static inline void slpi_ring_pop(struct slpi_ring *r,const struct slpi_frame *f)
{
    uint32_t n=slpi_frame_bytes(f->length);
    r->head=(r->head+n)%r->size;
    r->used-=n;
}
