// SPDX-License-Identifier: BSD-2-Clause-Patent
// The kernel's side of VideoToolbox's paravirtualized decoder. PongVtHost.cpp is the logic, without a kernel header:
// PongVideoToolbox.cpp has the I/O Kit classes and what is declared here as vt_os_*, tests/media/iris/vttest.cpp has them for the host.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "PongIris.h"
#ifdef __cplusplus
extern "C" {
#endif
struct vt_client;                       // one opened connection
struct vt_surface {                     // of a program; base is an address in the program
    uint32_t id,format; uint64_t base,size;
    struct {uint64_t width,height,offset,stride;} plane[2];
};
// ---- From the programs' threads ----
struct vt_client *vt_client_open(void *port);                           // NULL: no more of them
void vt_client_close(struct vt_client *c);                              // when it returns nothing of the program is touched any more
// bytes: a copy of ours. False: not taken, and the program's call has to fail; for a frame VideoToolbox then does what is to be done itself.
bool vt_message(struct vt_client *c,const uint8_t *bytes,uint32_t n,const uint32_t *surfaces,unsigned count);
// ---- From sysctl ----
int vt_switch(bool on);                 // off: returns when the block is off. 0 or an errno value
bool vt_is_on(void);
size_t vt_status(char *text,size_t room);
// ---- The one thread that decodes ----
static const uint32_t VtForever=~0u;
uint32_t vt_round(void);                // everything that can be done now; how many ms to wait then

// ---- What it needs ----
void vt_os_lock(void);                  // one lock over all of this state, never held while the decoder or a program's memory is used
void vt_os_unlock(void);
void vt_os_wake(void);                  // the thread, and who waits in vt_os_wait
void vt_os_wait(void);                  // until the next wake, at most 50 ms; the lock is given up meanwhile
void *vt_os_alloc(size_t n);            // zeroed, or NULL
void vt_os_free(void *p,size_t n);
void *vt_os_bytes(size_t n);            // for what programs send: not zeroed, and away from our own structures
void vt_os_bytes_free(void *p,size_t n);
bool vt_os_send(void *port,const uint8_t *bytes,uint32_t n);            // under the lock
void vt_os_drop(void *port);            // the client is through with it, and with its program
// Surfaces, one handle per session. Opened and looked up on the program's own thread, without the lock.
void *vt_os_surfaces(void *port);
bool vt_os_surface(void *surfaces,uint32_t id,struct vt_surface *s);
void vt_os_surface_done(void *surfaces,uint32_t id);
void vt_os_surfaces_close(void *surfaces);
// Maps the surface, for this picture only, and calls vt_copy. On the thread that decodes, without the lock.
bool vt_copy(uint8_t *to,const struct vt_surface *s,const struct iris_picture *p);
bool vt_os_copy(void *port,const struct vt_surface *s,const struct iris_picture *p);
// The decoder, for as long as programs use it. NULL: an operation of kern.pong_iris is at work, or everything is locked.
struct iris_state *vt_os_decoder(bool take);                            // take: from off, for this service. Held until
void vt_os_decoder_done(bool off);                                      // here; off: it is free for operations again
#ifdef __cplusplus
}
#endif
