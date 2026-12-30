/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* /dev/pongtee: the phone's secure world (Qualcomm's QTEE) for one root program, the fingerprint service. Shared by the kernel and that
 * program. The model is Linux's /dev/tee0 (drivers/tee/qcomtee), with memory copied instead of mapped:
 *   - memory objects: physically contiguous memory QTEE can be given; the program fills and reads them with PONG_TEE_COPY;
 *   - PONG_TEE_INVOKE calls one of QTEE's objects and returns when QTEE is done;
 *   - while it runs, QTEE may call a listener of the program (files for the trustlet). A second thread waits for that in
 *     PONG_TEE_WAIT, serves it out of the listener's memory object and answers with PONG_TEE_ANSWER.
 * One opener at a time. Closing gives back everything: a waiting QTEE gets an error, its objects are released, the memory is freed.
 * The sensor's supply, reset line and interrupt are here too, since nobody else uses them. */
#ifndef PONG_TEE_H
#define PONG_TEE_H
#include <stdint.h>
#include <sys/ioctl.h>

#define PONG_TEE_PATH "/dev/pongtee"
#define PONG_TEE_ARGS 12u
#define PONG_TEE_MEMORY_MAX (16u << 20)     /* one memory object */
#define PONG_TEE_BUFFER_MAX (32u << 10)     /* all buffers of one call together; larger things go through memory objects */

enum {PongTeeIn = 0, PongTeeOut = 1, PongTeeObjectIn = 2, PongTeeObjectOut = 3};   /* arguments in this order */
/* What an object number means: 0 none; QTEE's own objects as QTEE gave them; and these of the program's. */
#define PONG_TEE_ROOT 1u
#define PONG_TEE_MEMORY(id) (0x80000100u + (id))      /* id from PONG_TEE_ALLOC, 0..15 */
#define PONG_TEE_LISTENER(id) (0x80010000u + (id))    /* a listener by its Qualcomm number, 1..0xffff */

struct pong_tee_arg {uint32_t type, object; uint64_t data; uint32_t size, zero;};   /* Out: size is the room, then what came */
struct pong_tee_invoke {uint32_t object, op, count; int32_t result; struct pong_tee_arg arg[PONG_TEE_ARGS];};
struct pong_tee_alloc {uint32_t size, id;};
struct pong_tee_copy {uint32_t id, offset; uint64_t data; uint32_t size, write;};   /* write 1: into the memory object */
struct pong_tee_call {uint32_t listener, op; uint32_t timeout_ms, zero;};           /* WAIT; ETIMEDOUT when none came */
struct pong_tee_sensor {uint32_t power, reset_ms, level, edges;};                   /* reset_ms: how long to wait after a reset, 0 = none; edges: 0 */

#define PONG_TEE_ALLOC  _IOWR('T', 1, struct pong_tee_alloc)
#define PONG_TEE_FREE   _IOW('T', 2, uint32_t)
#define PONG_TEE_COPY   _IOW('T', 3, struct pong_tee_copy)
#define PONG_TEE_INVOKE _IOWR('T', 4, struct pong_tee_invoke)   /* result: QTEE's own, 0 = success */
#define PONG_TEE_WAIT   _IOWR('T', 5, struct pong_tee_call)
#define PONG_TEE_ANSWER _IOW('T', 6, int32_t)                    /* 0 = served */
#define PONG_TEE_SENSOR _IOWR('T', 7, struct pong_tee_sensor)    /* sets the supply, resets, returns the interrupt line */

/* The light for the optical sensor is elsewhere: sysctl kern.pong_finger_light (Panel/Panel.h) sets the panel to the sensor's brightness
 * for some milliseconds, a program in the user's session draws the disc (phone/finger/screen). */
#endif
