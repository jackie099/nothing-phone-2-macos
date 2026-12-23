/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Workers that decide something every 8 or 16 ms while something happens, and have nothing to decide while nothing does.
 *
 * The worker, after its ordinary wait, so that two of its looks are never closer than they used to be:
 *     seen = pong_quiet_seen(who);  look;  the ordinary wait;  if (nothing under way) pong_quiet_nap(who,seen,ms);
 * Whoever brings something to look at: make it visible, then pong_quiet_ring(who). What came after `seen` ends the nap at once.
 * PongQuiet.c has the switch. */
#pragma once
#ifdef __cplusplus
extern "C" {
#endif
enum {PongQuietGpu,PongQuietPanel,PongQuietWorkers};
unsigned pong_quiet_seen(unsigned who);
void pong_quiet_nap(unsigned who,unsigned seen,unsigned ms);
void pong_quiet_ring(unsigned who);     // Any context that may wake a thread, interrupts included. Cheap while the worker is awake.
#ifdef __cplusplus
}
#endif
