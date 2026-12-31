// SPDX-License-Identifier: BSD-2-Clause-Patent
/* LinkCount.c against made-up traffic whose numbers are known. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned long long clock_ms = 1; 
#include "LinkCount.c"
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); exit(1); } } while (0)
static u64 p_now(void) { return clock_ms; }
static const struct lx_platform plat = { .now_ms = p_now };
static char text[640];
static const char *line(unsigned n) { CHECK(nw_wifi_link_text(n, text, sizeof text) > 0, "line %u", n); return text; }
static unsigned value(unsigned n, const char *name, int at) { const char *p = strstr(line(n), name); CHECK(p, "%s in %s", name, text); p = strchr(p, '=') + 1; while (at--) p = strchr(p, '/') + 1; return strtoul(p, 0, 10); }
static void again(void) { nw_wifi_count_again = 1; nw_wifi_count_tick(); }
int main(void) {
  lx_plat = &plat; nw_wifi_count_tick(); CHECK(L.since == 1, "starts by itself");
  /* every frame alone, across the end of the number */
  for (unsigned i = 0; i < 4000; i++) { nw_wifi_rx_mpdu(0, !(i % 10)); nw_wifi_rx_seen(3, 2, 2, 9, 65000 + i, 1500, 1, 0, 1); }
  clock_ms = 1001; CHECK(value(1, "mpduPerPpdu", 0) == 4000 && value(1, " ppdu", 0) == 4000 && value(1, "again", 0) == 400 && !value(1, "inAmpdu", 0), "%s", text);
  CHECK(strstr(line(1), "Mbit/s=48.0 "), "%s", text); CHECK(value(2, "width", 2) == 4000 && value(2, "shortGi", 0) == 4000, "%s", text); CHECK(strstr(line(3), " ac/2/9=4000"), "%s", text);
  /* 500 aggregates of 40 frames over four rings that are read one after the other, A-MSDUs of two */
  again(); CHECK(!value(1, "msdu", 0) && !value(1, "mpduPerPpdu", 0), "counts from zero: %s", text); clock_ms += 500;
  for (unsigned p = 0; p < 500; p += 5) for (int ring = 0; ring < 4; ring++) for (unsigned q = p; q < p + 5; q++) for (int m = ring; m < 40; m += 4) { nw_wifi_rx_mpdu(1, 0); nw_wifi_rx_seen(4, 2, 2, 11, q * 3, 1500, 1, 0, 0); nw_wifi_rx_seen(4, 2, 2, 11, q * 3, 1500, 0, 0, 0); }
  CHECK(value(1, "mpduPerPpdu", 5) == 500 && value(1, " mpdu", 0) == 20000 && value(1, "msdu", 0) == 40000 && value(1, " ppdu", 0) == 500 && value(1, "inAmpdu", 0) == 20000, "%s", text);
  nw_wifi_rx_seen(3, 2, 1, 0, 9, 100, 1, 1, 0); CHECK(value(1, "group", 0) == 1 && value(1, " mpdu", 0) == 20000, "group frames apart");
  /* sent: 100 transmissions of 10, every tenth frame twice; two without a rate */
  for (unsigned p = 1; p <= 100; p++) for (int m = 0; m < 10; m++) nw_wifi_tx_seen(p, m ? 1 : 2, 1, p < 100 ? 1 | 2 << 1 | 3 << 3 | 7 << 11 : 0);
  nw_wifi_tx_seen(101, 200, 0, 0); CHECK(value(4, "framesPerPpdu", 3) == 100 && value(4, "framesPerPpdu", 0) == 1 && value(4, "tries", 1) == 100 && value(4, "tries", 4) == 1 && value(4, "acked", 0) == 1000 && value(4, "width", 2) == 990, "%s", text); CHECK(strstr(line(5), " ac/7=990"), "%s", text);
  /* what macOS shows. The tables of 802.11: 11ac 80 MHz two streams step 9 with the short pause 866.6 Mbit/s, 11n 40 MHz step 7 one stream 135,
   * 11ax 80 MHz two streams step 11 with the shortest pause 1201 */
  static const struct { unsigned ht, vht, he, streams, type, bw, sgi, mcs, kind, rate; } r[] = { { 1, 1, 0, 2, 3, 2, 1, 9, 3, 8666 }, { 1, 1, 0, 1, 3, 2, 0, 7, 3, 2925 }, { 1, 1, 0, 2, 3, 0, 0, 8, 3, 1560 },
    { 1, 0, 0, 1, 2, 1, 0, 7, 2, 1350 }, { 1, 0, 0, 2, 2, 0, 1, 7, 2, 1444 }, { 0, 0, 0, 1, 0, 0, 0, 4, 0, 540 }, { 0, 0, 0, 1, 1, 0, 0, 0, 0, 110 }, { 1, 1, 0, 2, 0, 0, 0, 3, 3, 0 }, { 1, 1, 0, 2, 3, 2, 0, 15, 3, 0 }, { 1, 1, 1, 2, 4, 2, 0, 9, 4, 9607 },
    { 1, 1, 1, 2, 4, 2, 0, 11, 4, 12009 }, { 1, 1, 1, 1, 4, 0, 3, 7, 4, 731 }, { 1, 1, 1, 2, 4, 1, 2, 11, 4, 5416 } };
  for (unsigned i = 0; i < ARRAY_SIZE(r); i++) { struct nw_link_now now; nw_wifi_peer_seen("x", r[i].streams, r[i].ht, r[i].vht, r[i].he, 80, 0, 0, 0); nw_wifi_link_now(&now); CHECK(!now.rate && now.width == 80 && now.kind == r[i].kind, "before the first frame");
    nw_wifi_tx_seen(i, 1, 1, 1 | r[i].bw << 1 | r[i].type << 3 | r[i].sgi << 9 | r[i].mcs << 11); nw_wifi_link_now(&now); CHECK(now.rate == r[i].rate, "%u: %u", i, now.rate);
    nw_wifi_tx_seen(i, 1, 1, 0); if (r[i].ht) nw_wifi_tx_seen(i, 1, 1, 1); nw_wifi_link_now(&now); CHECK(now.rate == r[i].rate, "a frame without a rate, or a slow broadcast, changes nothing"); }
  /* anything the descriptor can hold */
  for (int i = 0; i < 2000000; i++) { unsigned r = random(), s = random(); nw_wifi_rx_seen(r & 7, r >> 3 & 3, r >> 5 & 15, r >> 9 & 15, r >> 13 & 0xffff, 1500, s & 1, !(s & 30), s >> 5 & 1); nw_wifi_tx_seen(r & 1023, s & 255, r & 1, s); nw_wifi_rx_error(r, r >> 4 & 31); nw_wifi_window_seen(r & 31, s & 64); }
  nw_wifi_peer_seen("11ac-vht160", ~0u, 1, 1, 1, 160, ~0u, ~0u, 1);
  for (unsigned l = 0; l < 7; l++) { for (unsigned n = 1; n <= sizeof text; n++) { char *s = malloc(n); int r = nw_wifi_link_text(l, s, n); CHECK(r >= 0 && r < (int)n && strlen(s) == (size_t)r, "line %u in %u bytes: %d", l, n, r); free(s); } }
  CHECK(!nw_wifi_link_text(7, text, sizeof text), "end");
  again(); printf("PASS counters\n"); return 0; }
