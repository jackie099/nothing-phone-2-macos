// SPDX-License-Identifier: BSD-2-Clause-Patent
/* The whole test of joins and leaves (join_test.c) as one life of the real dispatcher, station and mac80211 part. A life is
 * broken off anywhere, also in the middle of nested waits and with a lock held, as when the firmware stops. */
#include <stdlib.h>
static void det_buf(void *, size_t); static unsigned det_uniform(unsigned);
extern void clock_read(void);
#define arc4random_buf det_buf
#define arc4random_uniform det_uniform
#define main join_main
#define JOIN_INC "clocked.inc"
#include "join_test.c"
#undef main
/* What the generated dispatcher takes from PongAth11k.c and the board. */
unsigned nw_wifi_own_round, nw_wifi_sweeps, nw_wifi_vector_pumps; static unsigned sent_away;
unsigned PongWifiVectors(void) { return 0; } unsigned PongWifiPollMs(void) { return 0; } int nw_wifi_may_say(const void *k) { return sent_away++ < 50; }
static unsigned long long seed = 88172645463325252ull;
static unsigned long long det(void) { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return seed; }
static void det_buf(void *p, size_t n) { for (size_t i = 0; i < n; i++) ((unsigned char *)p)[i] = det(); }
static unsigned det_uniform(unsigned n) { return det() % n; }
extern unsigned long lx_depth_peak;
/* All that is left of a life that came to its end. */
unsigned long life(int *deepest) { join_main(); unsigned long h = 5381; for (const char *s = lines; *s; s++) h = h * 33 + (unsigned char)*s; *deepest = lx_depth_peak; return h * 33 + checks; }
