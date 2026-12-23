/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Memory bandwidth votes of the CPU's side (kern.pong_memvote). For drivers: say what you need, and 0, 0 when you are done.
 * May sleep, up to 0.35 s when another driver or the hardware is slow: thread context only, no spin lock held.
 * 0: in force. ENXIO: the service is off, the request is kept and counts from the moment it is turned on. EIO: the hardware
 * did not take it and the service is off until root turns it on again. Drivers go on without the vote in both cases. */
#ifndef PONG_MEM_VOTE_H
#define PONG_MEM_VOTE_H
#include <stdbool.h>
#include <stdint.h>
/* The floor at boot, kern.pong_memvote_floor. 0: no vote ever goes below the bootloader's (about 1987 MHz). 1: a quiet phone goes
 * down to the idle GPU's row (547 MHz), about 65 mW less; the disk's link loses frames when DRAM is slow, so its first request after
 * a pause waits until its vote is in force, and the vote stays while one is under way. "The disk" in the README. */
#ifndef PONG_MEM_DISK_VOTES
#define PONG_MEM_DISK_VOTES 1
#endif
enum { PongMemDiskVotes=PONG_MEM_DISK_VOTES,PongMemDiskPeak=12000000 };     // kB/s: Linux patch 0154, HS-G4
enum { PongMemCpu,PongMemUfs,PongMemIris,PongMemTest,PongMemClients };
#ifdef __cplusplus
extern "C" {
#endif
int pong_memvote_set(unsigned client,uint32_t avg_kbps,uint32_t peak_kbps);
void pong_memvote_touch(void);      // A finger reported. Never waits
/* The disk driver, before the first doorbell of a request, and pong_memvote_ufs_done after its last answer: always in pairs, they
 * may nest. Asks for PongMemDiskPeak and holds it until 500 ms after the last pair. With the high floor it never waits. With the low one it sleeps until
 * the vote is in force, about 0.1 ms, so threads only and no spin lock. True: in force, or the service is off. False: with the high
 * floor on its way, with the low one the voting block gave no answer for half a second. */
bool pong_memvote_disk(void);
void pong_memvote_ufs_done(void);
#ifdef __cplusplus
}
#endif
#endif
