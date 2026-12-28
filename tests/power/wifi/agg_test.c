// SPDX-License-Identifier: BSD-2-Clause-Patent
/* Received aggregates: the station of the driver, as built, against the made-up access point of the key renewal test (harness.inc, cut out
 * of rekey_test.c by station.py) and a model of the radio's reorder windows. Made-up keys and addresses only. */
static unsigned g_freq = 5765;
struct sk_buff; struct ieee80211_hw; struct ieee80211_vif; struct ieee80211_ampdu_params;
static unsigned extra(unsigned char *); static void on_air(struct sk_buff *);
static int op_ampdu(struct ieee80211_hw *, struct ieee80211_vif *, struct ieee80211_ampdu_params *);
#include "harness.inc"

static int with_ht = 1, with_he = 1;
static unsigned extra(unsigned char *b) {   /* HT and VHT, 80 MHz around channel 155, two streams, HE */
  unsigned n = 0; if (!with_ht) return 0;
  u8 ht[28] = { 45, 26, 0xef, 0x09, 0x17, 0xff, 0xff }, hto[24] = { 61, 22, 153, 0x05 }, vht[14] = { 191, 12, 0xb2, 0x01, 0x80, 0x33, 0xfa, 0xff, 0, 0, 0xfa, 0xff }, vhto[7] = { 192, 5, 1, 155, 0, 0xfa, 0xff }, he[24] = { 255, 22, 35 };
  hto[3] = 0x07;   /* 40 MHz with the second channel below: 153 is the upper one of 149+153 */
  memcpy(b + n, ht, 28); n += 28; memcpy(b + n, hto, 24); n += 24; memcpy(b + n, vht, 14); n += 14; memcpy(b + n, vhto, 7); n += 7; if (with_he) { memcpy(b + n, he, 24); n += 24; } return n; }

/* ---- the radio's windows and what went out ---- */
static struct { int size; unsigned ssn, starts, stops; } win[16]; static int refuse, calls;
static struct { unsigned n, mark; u8 b[64]; } out[64]; static unsigned outs;
static int op_ampdu(struct ieee80211_hw *hw, struct ieee80211_vif *v, struct ieee80211_ampdu_params *p) {
  calls++; CHECK(hw == g_hw && v == g_vif && p->sta && p->sta == C.sta && C.sta_state >= IEEE80211_STA_ASSOC, "a live station"); CHECK(p->tid < 8, "tid");
  if (p->action == IEEE80211_AMPDU_RX_START) {
    CHECK(!win[p->tid].size, "tid %d: the old window was closed first", p->tid); CHECK(p->buf_size >= 1 && p->buf_size <= 64, "window %u", p->buf_size);
    if (refuse) { refuse--; return -EIO; }
    win[p->tid].size = p->buf_size; win[p->tid].ssn = p->ssn; win[p->tid].starts++; return 0; }
  CHECK(p->action == IEEE80211_AMPDU_RX_STOP && win[p->tid].size, "only what runs is stopped"); win[p->tid].size = 0; win[p->tid].stops++; return 0; }
static void on_air(struct sk_buff *skb) {
  struct ieee80211_hdr *h = (void *)skb->data; CHECK(skb->len >= 24 + 6 && skb->len < 24 + 64 && !memcmp(h->addr1, AP, 6) && !memcmp(h->addr2, STA, 6) && !memcmp(h->addr3, AP, 6) && h->frame_control == cpu_to_le16(0xd0), "header");
  out[outs % 64].n = skb->len - 24; out[outs % 64].mark = skb->mark; memcpy(out[outs % 64].b, skb->data + 24, skb->len - 24); outs++; }
/* The model and the station agree at all times. */
static void same(void) { for (int i = 0; i < 8; i++) CHECK(win[i].size == (C.ba[i].on ? C.ba[i].size : 0), "tid %d: %d in the radio, %d here", i, win[i].size, C.ba[i].on ? C.ba[i].size : 0); }
static unsigned ask(unsigned tid, unsigned size, unsigned token, unsigned ssn, unsigned timeout, unsigned flags) {   /* returns the status, 999 without an answer */
  unsigned cap = flags | tid << 2 | size << 6, before = outs; u8 b[9] = { 3, 0, token, cap, cap >> 8, timeout, timeout >> 8, ssn << 4, ssn >> 4 };
  mgmt(IEEE80211_STYPE_ACTION, b, 9); same();
  while (before != outs && out[before % 64].b[1] == 2) before++;
  if (before == outs) return 999;
  const u8 *r = out[(outs - 1) % 64].b; unsigned c = r[5] | r[6] << 8;
  CHECK(outs == before + 1 && out[(outs - 1) % 64].n == 9 && out[(outs - 1) % 64].mark == 3 && r[0] == 3 && r[1] == 1 && r[2] == token && (c & 3) == 3 && (c >> 2 & 15) == tid && (r[7] | r[8] << 8) == timeout, "form of the answer");
  unsigned status = r[3] | r[4] << 8; if (!status) CHECK((c >> 6) == (unsigned)win[tid].size, "the window we name is the radio's"); return status; }
static void delba(unsigned tid, int by_sender) { u8 b[6] = { 3, 2, 0, tid << 4 | (by_sender ? 8 : 0), 1, 0 }; mgmt(IEEE80211_STYPE_ACTION, b, 6); same(); }
static void fresh(int mode) { nw_wifi_disconnect(); spin(5); memset(win, 0, sizeof win); nw_wifi_agg = 1; refuse = 0; join(mode); same(); outs = 0; calls = 0; }

static void answers(void) {
  fresh(0); CHECK(C.sta->deflink.ht_cap.ht_supported && C.sta->deflink.vht_cap.vht_supported && g_width == NL80211_CHAN_WIDTH_80 && C.sta->deflink.rx_nss == 2, "VHT80, two streams");
  CHECK(ap_seen[0] && ap_seen[1] && ap_seen[2] == with_he, "what the access point offers");
  CHECK(!ask(0, 64, 5, 100, 0, 3) && win[0].size == 64 && win[0].ssn == 100 && win[0].starts == 1, "the usual request");
  CHECK(!ask(0, 64, 5, 100, 0, 3) && win[0].starts == 1 && !win[0].stops, "the same again: only the answer");
  CHECK(ask(0, 64, 5, 100, 7, 3) == 37 && win[0].size == 64 && !win[0].stops, "the same with another timeout");
  CHECK(!ask(0, 32, 6, 4095, 9, 2) && win[0].size == 32 && win[0].ssn == 4095 && win[0].starts == 2 && win[0].stops == 1, "a new one replaces it");
  CHECK(!ask(0, 64, 6, 4095, 9, 2) && win[0].size == 32, "a repeated one does not widen it");
  CHECK(!ask(5, 0, 1, 0, 0, 3) && win[5].size == 64 && win[0].size == 32, "no size: the largest"); CHECK(!ask(6, 256, 1, 0, 0, 3) && win[6].size == 64, "more than HT and VHT have"); CHECK(!ask(7, 1, 0, 1, 0, 3) && win[7].size == 1, "one");
  int c = calls; CHECK(ask(8, 64, 1, 0, 0, 3) == 37 && ask(15, 64, 1, 0, 0, 3) == 37 && calls == c, "no such class"); CHECK(ask(1, 64, 1, 0, 0, 1) == 38 && calls == c, "delayed kind");
  refuse = 1; CHECK(ask(1, 64, 1, 0, 0, 3) == 37 && !win[1].size, "the radio refuses"); CHECK(!ask(1, 64, 1, 0, 0, 3) && win[1].size == 64, "and takes the next one");
  refuse = 1; CHECK(ask(1, 64, 2, 0, 0, 3) == 37 && !win[1].size, "refused while one runs: that one is gone, and we know");
  delba(5, 1); CHECK(!win[5].size && win[5].stops == 1, "the access point ends it"); delba(5, 1); CHECK(win[5].stops == 1, "twice"); delba(6, 0); CHECK(win[6].size == 64, "not about what we receive"); delba(15, 1);
  spin(500); CHECK(!lost && C.state == NW_STA_UP && win[0].size == 32, "nothing else moves"); }
static void ignored(void) {
  fresh(0); u8 b[9] = { 3, 0, 1, 3, 16, 0, 0, 0, 0 }; struct sk_buff *skb;
#define FRAME(change) do { skb = alloc_skb(400, 0); struct ieee80211_mgmt *m = skb_put_zero(skb, 24); m->frame_control = cpu_to_le16(IEEE80211_STYPE_ACTION); memcpy(m->da, STA, 6); memcpy(m->sa, AP, 6); memcpy(m->bssid, AP, 6); skb_put_data(skb, b, 9); change; rx(skb, 0); } while (0)
  FRAME(m->sa[5]++); FRAME(m->da[5]++); FRAME(m->bssid[5]++); FRAME(memset(m->da, 0xff, 6)); FRAME(m->frame_control |= cpu_to_le16(IEEE80211_FCTL_PROTECTED)); CHECK(!outs && !calls, "not from our access point to us"); FRAME((void)0); CHECK(outs == 1 && calls == 1, "the same frame unchanged");
  for (unsigned n = 0; n < 9; n++) { u8 *s = malloc(n); memcpy(s, b, n); on_action(s, n); free(s); } { u8 d[6] = { 3, 2, 0, 8, 1, 0 }; for (unsigned n = 2; n < 6; n++) { u8 *s = malloc(n); memcpy(s, d, n); on_action(s, n); free(s); } }
  CHECK(outs == 1 && calls == 1 && win[0].size == 64 && ba_counts[BaBad] == 13, "short ones");
  u8 other[9] = { 4, 9 }; mgmt(IEEE80211_STYPE_ACTION, other, 9); u8 resp[9] = { 3, 1, 1, 0, 0, 3, 16 }; mgmt(IEEE80211_STYPE_ACTION, resp, 9); u8 odd[9] = { 3, 77 }; mgmt(IEEE80211_STYPE_ACTION, odd, 9); CHECK(outs == 1 && calls == 1, "other action frames");
  nw_wifi_disconnect(); spin(5); memset(win, 0, sizeof win); outs = calls = 0; mgmt(IEEE80211_STYPE_ACTION, b, 9); CHECK(!outs && !calls, "without a link");
  with_ht = 0; fresh(0); CHECK(ask(0, 64, 1, 0, 0, 3) == 37 && !calls, "an access point without HT"); with_ht = 1; }
static void window_switch(void) {
  fresh(0); nw_wifi_agg = 0; CHECK(ask(0, 64, 1, 0, 0, 3) == 999 && !calls, "off: no answer, as before"); nw_wifi_agg = 8; CHECK(!ask(0, 64, 2, 0, 0, 3) && win[0].size == 8, "at most eight"); CHECK(!ask(1, 4, 2, 0, 0, 3) && win[1].size == 4, "and what is asked");
  nw_wifi_agg = 0; outs = 0; spin(250); same(); CHECK(!win[0].size && !win[1].size && outs == 2 && !lost, "off on a live link"); for (int i = 0; i < 2; i++) CHECK(out[i].n == 6 && out[i].b[0] == 3 && out[i].b[1] == 2 && !out[i].b[2] && out[i].b[3] == i << 4 && out[i].b[4] == 37 && !out[i].mark, "end of class %d, as its receiver", i);
  spin(1000); CHECK(outs == 2, "said once"); nw_wifi_agg = 1; CHECK(!ask(0, 64, 2, 0, 0, 3) && win[0].size == 64, "on again: the next request, even with an old token"); }
static void life(void) {
  fresh(0); ask(0, 64, 1, 0, 0, 3); ask(6, 64, 1, 0, 0, 3); calls = 0; outs = 0; nw_wifi_disconnect(); spin(5); CHECK(calls == 2 && !win[0].size && !win[6].size && !outs && !C.ba[0].on && !C.ba[6].on, "a leave closes the windows, without a word");
  fresh(0); CHECK(!ask(0, 64, 1, 0, 0, 3) && win[0].starts == 1, "the next join starts with nothing"); u8 r[2] = { 3, 0 }; mgmt(IEEE80211_STYPE_DEAUTH, r, 2); CHECK(lost == 1 && !C.ba[0].on && !win[0].size, "the access point leaves");
  fresh(0); ask(0, 64, 1, 0, 0, 3); lost = 0; outs = 0; { int at = g_ms; while (!lost && g_ms - at < 9000) { nw_wifi_data_unacked++; nw_sta_run(); lx_pump(); g_ms += 10; } } CHECK(lost == 1 && !win[0].size && !outs, "the access point is gone"); fresh(0); CHECK(!ask(0, 64, 1, 0, 0, 3), "and is back"); nw_wifi_disconnect(); spin(5);
  /* while the keys are not there yet, as Linux does */
  memset(win, 0, sizeof win); spin(5); beacon(); ap.idx = 1; nw_wifi_connect_pmk((const u8 *)SSID, strlen(SSID), 0, ap.pmk); spin(20); CHECK(C.state == NW_STA_KEYS && !ask(0, 64, 1, 0, 0, 3) && win[0].size == 64, "between association and keys"); }
static void renewal(void) {
  fresh(3); auto_ack = 0; ask(0, 64, 1, 0, 0, 3); ask(5, 32, 1, 0, 0, 3); outs = 0; new_gtk(2); group_msg(2, ++ap.rc, 7); CHECK(sent.info == 0x302 && slot[2].sets == 1 && !outs && win[0].size == 64 && !lost, "a group key changes nothing here");
  arc4random_buf(ap.anonce, 32); sent.info = 0; msg1(0x28a, 1); memcpy(ap.snonce, sent.frame + 17, 32); derive(ap.anonce, ap.snonce, ap.next); msg3(2, 0, 1); CHECK(m4_pending && win[0].size == 64 && !outs, "still under the old key");
  ack(1); spin(1); same(); CHECK(slot[0].sets == 2 && !lost && !win[0].size && !win[5].size && outs == 2 && out[0].b[1] == 2 && out[1].b[1] == 2, "both classes end with the pairwise key");
  memcpy(ap.ptk, ap.next, 48); CHECK(!ask(0, 64, 2, 9, 0, 3) && win[0].size == 64, "and start again under the new one"); spin(9000); CHECK(!lost && win[0].size == 64, "the link stays"); }
static void noise(void) {
  fresh(0); for (int i = 0; i < 300000; i++) { u8 b[24]; unsigned n = 2 + arc4random_uniform(20); arc4random_buf(b, n); if (i & 3) { b[0] = 3; b[1] = arc4random_uniform(4); } if (!(i % 1000)) nw_wifi_agg = arc4random_uniform(66) % 65; if (!(i % 77)) refuse = 1;
    u8 *s = malloc(n); memcpy(s, b, n); on_action(s, n); free(s); same(); if (!(i % 5000)) spin(110); if (!nw_wifi_agg && !(i % 5000)) for (int t = 0; t < 8; t++) CHECK(!win[t].size, "off"); }
  CHECK(!lost && C.state == NW_STA_UP, "the link stays"); u8 *text = 0; for (unsigned n = 1; n < 640; n += 7) { text = malloc(n); nw_wifi_agg_text((char *)text, n); CHECK(strlen((char *)text) < n, "text"); free(text); }
  char all[640]; unsigned full = nw_wifi_agg_text(all, sizeof all); CHECK(full < sizeof all, "%u bytes", full); printf("  %s\n", all); }

int main(void) {
  lx_plat = &plat; lx_root_init(); setvbuf(stdout, 0, _IOLBF, 0);
  static struct ieee80211_supported_band band; static struct ieee80211_channel ch; static struct ieee80211_rate rates[8]; static const int br[8] = { 60, 90, 120, 180, 240, 360, 480, 540 };
  for (int i = 0; i < 8; i++) rates[i].bitrate = br[i]; ch.center_freq = 5765; ch.band = NL80211_BAND_5GHZ; band.channels = &ch; band.n_channels = 1; band.bitrates = rates; band.n_bitrates = 8;
  band.ht_cap.ht_supported = true; band.ht_cap.cap = 0x9ef; band.ht_cap.mcs.rx_mask[0] = band.ht_cap.mcs.rx_mask[1] = 0xff; band.vht_cap.vht_supported = true; band.vht_cap.cap = 0x338001b2; band.vht_cap.vht_mcs.rx_mcs_map = band.vht_cap.vht_mcs.tx_mcs_map = cpu_to_le16(0xfffa);
  struct ieee80211_hw *hw = ieee80211_alloc_hw_nm(64, &ops, "t"); hw->wiphy->bands[NL80211_BAND_5GHZ] = &band; hw->sta_data_size = 64; hw->vif_data_size = 64; hw->chanctx_data_size = 16;
  memcpy(hw->wiphy->perm_addr, STA, 6); struct nw_wifi_events ev = { ev_scan, ev_conn, ev_lost, ev_rx }; nw_wifi_set_events(&ev);
  nw_pbkdf2_sha1(PASS, strlen(PASS), (const u8 *)SSID, strlen(SSID), 4096, ap.pmk, 32); nw_sta_ready(hw); spin(5); beacon(); nw_sta_scan_done(false);
#define RUN(t) do { int c = checks; t(); printf("PASS %-15s %d checks\n", #t, checks - c); } while (0)
  RUN(answers); RUN(ignored); RUN(window_switch); RUN(life); RUN(renewal); RUN(noise); with_he = 0; RUN(answers); return 0; }
