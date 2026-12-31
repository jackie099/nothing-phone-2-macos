/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* What the radio says about the frames it receives and sends: rate, width,
 * streams, repetitions, and how many frames share one transmission (PPDU).
 * Written by the Wi-Fi dispatcher only, read from any thread; a reader can
 * see one frame counted in one place and not yet in another. Counts only: no
 * names, no addresses, no data. build-pong-ath11k.py puts the calls into
 * the driver. */
#include "lx_pci.h"
#include "lx_plat.h"
#include "../LinkNow.h"

enum { Kinds = 5, Streams = 2, Rates = 12, Sizes = 7, Tries = 5, Open = 64, Errors = 16 };
static struct {
  u64 since, rx_bytes;
  unsigned rx_msdu, rx_mpdu, rx_ampdu, rx_retry, rx_group, rx_short_gi, rx_ppdu;
  unsigned rx_rate[Kinds][Streams][Rates], rx_width[4], rx_size[Sizes];
  unsigned tx_frames, tx_acked, tx_ppdu, tx_tries[Tries], tx_rate[Kinds][Rates], tx_width[4], tx_size[Sizes];
  unsigned window_ok, window_failed, error[2][Errors];
} L;
static struct { unsigned n; u16 id; } rx_open[Open];   /* transmissions whose frames may still arrive: the four rings are not in step */
static unsigned tx_id, tx_run, tx_last;                  /* tx_last: the rate of the last frame that went as fast as the link can */
static struct { const char *mode; unsigned streams, ht, vht, he, width, bytes, density, one_chain; } peer = { "none" };
static unsigned window[8];
static const char *const kind[Kinds] = { "a", "b", "n", "ac", "ax" };
unsigned nw_wifi_count_again;                           /* kern.pong_wifi=10: count from here */

static unsigned size_class(unsigned n) { unsigned k = 0; while (n > 1 && k < Sizes - 1) { n >>= 1; k++; } return k; }

void nw_wifi_peer_seen(const char *mode, unsigned streams, unsigned ht, unsigned vht, unsigned he, unsigned width, unsigned bytes, unsigned density, unsigned one_chain) {
  tx_last = 0; peer.mode = mode; peer.streams = streams; peer.ht = ht; peer.vht = vht; peer.he = he; peer.width = width; peer.bytes = bytes; peer.density = density; peer.one_chain = one_chain; }
void nw_wifi_window_seen(unsigned tid, unsigned frames) { if (tid < 8) window[tid] = frames; }
void nw_wifi_window_done(int ok) { if (ok) L.window_ok++; else L.window_failed++; }
/* from: 0 the reorder unit's exception ring, 1 the release ring. Codes: enum hal_reo_dest_ring_error_code. */
unsigned nw_wifi_rx_errors;                             /* since the start, for the report of a join */
void nw_wifi_rx_error(unsigned from, unsigned code) { nw_wifi_rx_errors++; L.error[from & 1][code < Errors ? code : Errors - 1]++; }
/* One received MPDU, from its entry in the reorder unit's ring. */
void nw_wifi_rx_mpdu(int in_ampdu, int again) { if (in_ampdu) L.rx_ampdu++; if (again) L.rx_retry++; }

/* One received MSDU. id is the one of its transmission. */
void nw_wifi_rx_seen(unsigned type, unsigned width, unsigned streams, unsigned mcs, unsigned id, unsigned len, int first, int group, int short_gi) {
  if (group) { L.rx_group++; return; }
  L.rx_msdu++; L.rx_bytes += len;
  if (!first) return;                                   /* a further part of an A-MSDU */
  L.rx_mpdu++; L.rx_width[width & 3]++; if (short_gi) L.rx_short_gi++;
  if (type < Kinds) L.rx_rate[type][streams > 1][mcs < Rates ? mcs : Rates - 1]++;
  unsigned at = id % Open;
  if (rx_open[at].n && rx_open[at].id == (u16)id) { rx_open[at].n++; return; }
  if (rx_open[at].n) L.rx_size[size_class(rx_open[at].n)]++;
  rx_open[at].id = id; rx_open[at].n = 1; L.rx_ppdu++; }

enum { Old, OldSlow, Ht, Vht, He };                      /* the radio's names for the ways to send, as in kind[] */
static unsigned best(void) { return peer.he ? He : peer.vht ? Vht : peer.ht ? Ht : Old; }
/* 100 kbit/s. Data carriers times bits and coding of the step (in sixths), in 4 us or, with the short pause, 3.6 us. Wi-Fi 6: 12.8 us and a pause of
 * 0.8, 1.6 or 3.2. */
static unsigned rate_of(unsigned rate, unsigned streams) {
  static const u16 old[8] = { 480, 240, 120, 60, 540, 360, 180, 90 }, slow[8] = { 110, 55, 20, 10, 110, 55, 20, 0 }, carriers[4] = { 52, 108, 234, 468 }, narrow[4] = { 234, 468, 980, 1960 }, wait[4] = { 816, 816, 864, 960 };
  static const u8 sixths[Rates] = { 3, 6, 9, 12, 18, 24, 27, 30, 36, 40, 45, 50 };
  unsigned type = rate >> 3 & 15, mcs = rate >> 11 & 15;
  if (!(rate & 1) || type > He || mcs >= Rates) return 0;
  if (type < Ht) return mcs < 8 ? (type ? slow : old)[mcs] : 0;
  unsigned bits = (type == He ? narrow : carriers)[rate >> 1 & 3] * sixths[mcs] * (streams ? streams : 1);
  if (type == He) return bits * 100 / wait[rate >> 9 & 3];
  return rate >> 9 & 1 ? bits * 100 / 216 : bits * 10 / 24; }
/* The link for macOS, from any thread. The completion does not name the streams: the agreed ones, as Linux takes them (peer_nss). */
void nw_wifi_link_now(struct nw_link_now *out) {
  unsigned rate = __atomic_load_n(&tx_last, __ATOMIC_RELAXED);
  out->kind = best(); out->width = peer.width; out->mcs = rate >> 11 & 15; out->rate = rate_of(rate, peer.streams); }

/* One sent frame, from its completion. rate: HAL_TX_RATE_STATS_INFO0. */
void nw_wifi_tx_seen(unsigned id, unsigned tries, int acked, unsigned rate) {
  L.tx_frames++; if (acked) L.tx_acked++;
  L.tx_tries[!tries ? 0 : tries < 4 ? tries - 1 : tries < 8 ? 3 : 4]++;
  if (rate & 1) { unsigned type = rate >> 3 & 15, mcs = rate >> 11 & 15; if (type >= best()) __atomic_store_n(&tx_last, rate, __ATOMIC_RELAXED); L.tx_width[rate >> 1 & 3]++; if (type < Kinds) L.tx_rate[type][mcs < Rates ? mcs : Rates - 1]++; }
  if (tx_run && id == tx_id) { tx_run++; return; }
  if (tx_run) L.tx_size[size_class(tx_run)]++;
  tx_id = id; tx_run = 1; L.tx_ppdu++; }

/* Outer loop of the dispatcher. */
void nw_wifi_count_tick(void) {
  if (!__atomic_exchange_n(&nw_wifi_count_again, 0u, __ATOMIC_ACQ_REL) && L.since) return;
  memset(&L, 0, sizeof L); memset(rx_open, 0, sizeof rx_open); tx_run = 0; L.since = lx_now_ms(); }

static int put(char *out, unsigned n, int at, const char *format, ...) {
  if (at < 0 || (unsigned)at >= n) return at;
  va_list a; va_start(a, format); int k = vsnprintf(out + at, n - at, format, a); va_end(a);
  return k < 0 ? at : (unsigned)(at + k) >= n ? (int)n - 1 : at + k; }
static int row(char *out, unsigned n, int at, const char *name, const unsigned *v, unsigned count) {
  at = put(out, n, at, " %s=", name); for (unsigned i = 0; i < count; i++) at = put(out, n, at, i ? "/%u" : "%u", v[i]); return at; }
#define SIZES "(1,2-3,4-7,8-15,16-31,32-63,64+)"
/* One line of the report without its end, 0 behind the last one. */
int nw_wifi_link_text(unsigned line, char *out, unsigned n) {
  int at = 0; unsigned sizes[Sizes];
  switch (line) {
  case 0:
    at = put(out, n, at, "link: mode=%s streams=%u ht=%u vht=%u he=%u width=%u maxAmpdu=%u density=%u oneChain=%u windowSet=%u/%u", peer.mode, peer.streams, peer.ht, peer.vht, peer.he,
             peer.width, peer.bytes, peer.density, peer.one_chain, L.window_ok, L.window_ok + L.window_failed);
    return row(out, n, at, "window(tid0-7)", window, 8);
  case 1: {
    u64 ms = L.since ? lx_now_ms() - L.since : 0, kbit = ms ? L.rx_bytes * 8 / ms : 0;
    memcpy(sizes, L.rx_size, sizeof sizes); for (unsigned i = 0; i < Open; i++) if (rx_open[i].n) sizes[size_class(rx_open[i].n)]++;
    at = put(out, n, at, "rx: ms=%llu kB=%llu Mbit/s=%llu.%llu msdu=%u mpdu=%u inAmpdu=%u again=%u group=%u ppdu=%u", (unsigned long long)ms, (unsigned long long)(L.rx_bytes / 1000),
             (unsigned long long)(kbit / 1000), (unsigned long long)(kbit % 1000 / 100), L.rx_msdu, L.rx_mpdu, L.rx_ampdu, L.rx_retry, L.rx_group, L.rx_ppdu);
    return row(out, n, at, "mpduPerPpdu" SIZES, sizes, Sizes); }
  case 2:
    at = put(out, n, at, "rx: shortGi=%u", L.rx_short_gi);
    return row(out, n, at, "width(20,40,80,160)", L.rx_width, 4);
  case 3:
    at = put(out, n, at, "rx rates 802.11/streams/mcs:");
    for (int t = Kinds - 1; t >= 0; t--) for (int s = Streams - 1; s >= 0; s--) for (int m = Rates - 1; m >= 0; m--)
      if (L.rx_rate[t][s][m]) at = put(out, n, at, " %s/%d/%d=%u", kind[t], s + 1, m, L.rx_rate[t][s][m]);
    return at;
  case 4:
    memcpy(sizes, L.tx_size, sizeof sizes); if (tx_run) sizes[size_class(tx_run)]++;
    at = put(out, n, at, "tx: frames=%u acked=%u ppdu=%u", L.tx_frames, L.tx_acked, L.tx_ppdu);
    at = row(out, n, at, "tries(1,2,3,4-7,8+)", L.tx_tries, Tries); at = row(out, n, at, "framesPerPpdu" SIZES, sizes, Sizes);
    return row(out, n, at, "width(20,40,80,160)", L.tx_width, 4);
  case 5:
    at = put(out, n, at, "tx rates 802.11/mcs:");
    for (int t = Kinds - 1; t >= 0; t--) for (int m = Rates - 1; m >= 0; m--) if (L.tx_rate[t][m]) at = put(out, n, at, " %s/%d=%u", kind[t], m, L.tx_rate[t][m]);
    return at;
  case 6:
    at = put(out, n, at, "rx errors ring/code:");
    for (int f = 0; f < 2; f++) for (int c = 0; c < Errors; c++) if (L.error[f][c]) at = put(out, n, at, " %d/%d=%u", f, c, L.error[f][c]);
    return at;
  default: return 0; } }
