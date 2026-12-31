// SPDX-License-Identifier: BSD-2-Clause-Patent
/* The station of the driver, as built, against a fake access point (after UniXNU's tests/sta_sim.c) and a model of the radio's key slots.
 * Twice: the broadcasts in CCMP, and in TKIP as in a mixed WPA/WPA2 network.
 * All keys, names and addresses are made up here. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nw_sta_pong.c"

static u64 g_ms = 1000; static int checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { printf("FAIL %s:%d: ", __func__, __LINE__); printf(__VA_ARGS__); printf("\n"); exit(1); } } while (0)
static u64 p_now(void) { return g_ms; }
static void p_sleep(unsigned ms) { g_ms += ms; }
static void p_poll(void) {}
static void p_log(int l, const char *s) { if (getenv("V")) printf("  [%d %llu] %s\n", l, (unsigned long long)g_ms, s); }
static void p_halt(void) { printf("halt\n"); abort(); }
static void *p_alloc(size_t n) { return malloc(n); }
static void p_free(void *p) { free(p); }
static void *p_dma_alloc(size_t n, uint64_t *b) { void *p = calloc(1, n + 64); *b = (uint64_t)p; return p; }
static void p_dma_free(size_t n, void *p, uint64_t b) { free(p); }
static uint64_t p_dma_map(void *p, size_t n, int d) { return (uint64_t)p; }
static void p_dma_sync(uint64_t b, size_t n, int d) {}
static int p_fw(const char *n, const u8 **d, size_t *s) { return -1; }
static const struct lx_platform plat = { p_now, p_sleep, p_poll, p_log, p_halt, p_alloc, p_free, p_dma_alloc, p_dma_free, p_dma_map, p_dma_sync, p_fw };
struct nw_wifi_stats nw_wifi_stats;
unsigned nw_wifi_data_acked, nw_wifi_data_unacked;
void nw_wifi_htt_stats(int t) {} void nw_wifi_rx_state(char *b, int n) {} void nw_wifi_ring_state(char *b, int n) {}
void nw_wifi_tx_reasons(char *b, int n) { *b = 0; }
void PongWifiRandom(void *p, size_t n) { arc4random_buf(p, n); }
#ifdef OLD
unsigned nw_wifi_rekey, nw_wifi_rekey_test;
#endif

/* ---- the access point ---- */
static const u8 AP[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 }, STA[6] = { 0x02, 0xaa, 0xbb, 0xcc, 0xdd, 0xee };
static const char *SSID = "made-up", *PASS = "not a real one";
static int tkip; static u8 RSN[22] = { 48, 20, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 2, 0, 0 };
static struct { u8 pmk[32], ptk[48], next[48], anonce[32], snonce[32], gtk[4][32]; int idx; u64 rc; } ap;

/* ---- the radio: what set_key left in it ---- */
#define GROUP (tkip ? 32 : 16)   /* the group key: with TKIP two MIC keys behind it, the access point's sending one first */
#define KDE (8 + GROUP)
static struct { u8 key[32]; int on, sets, clears; } slot[4];
static int holds(int i, const u8 *k) { return slot[i].on && !memcmp(slot[i].key, k, 16) && (!tkip || (!memcmp(slot[i].key + 24, k + 16, 8) && !memcmp(slot[i].key + 16, k + 24, 8))); }
static int fail_set, lost, done = -1, delivered, auto_ack = 1, m4_pending;
static struct { unsigned n, info, dlen; u64 rc; u8 frame[200]; } sent;   /* the last EAPOL frame of the station */
static int op_setkey(struct ieee80211_hw *hw, enum set_key_cmd cmd, struct ieee80211_vif *v, struct ieee80211_sta *s, struct ieee80211_key_conf *k) {
  int i = k->keyidx; CHECK(!(k->flags & IEEE80211_KEY_FLAG_PAIRWISE) == !!i && !!s == !i, "slot 0 is the pairwise key's");
  CHECK(cmd != SET_KEY || (i && tkip ? k->cipher == WLAN_CIPHER_SUITE_TKIP && k->keylen == 32 && k->iv_len == 8 && k->icv_len == 4 : k->cipher == WLAN_CIPHER_SUITE_CCMP && k->keylen == 16 && k->iv_len == 8 && k->icv_len == 8), "cipher and lengths of slot %d", i);
  if (cmd != SET_KEY) { CHECK(slot[i].on, "cleared slot %d was set", i); slot[i].on = 0; slot[i].clears++; return 0; }
  g_ms += 3; if (fail_set) { fail_set--; return -EINVAL; }
  CHECK(!slot[i].on || memcmp(slot[i].key, k->key, 16), "slot %d: the same key is never installed twice", i);
  memcpy(slot[i].key, k->key, k->keylen); slot[i].on = 1; slot[i].sets++; return 0; }

static void rx(struct sk_buff *skb, u32 flags) { struct ieee80211_rx_status *st = IEEE80211_SKB_RXCB(skb); memset(st, 0, sizeof *st); st->freq = 2437; st->signal = -47; st->flag = flags; nw_sta_rx(skb); kfree_skb(skb); }
static void mgmt(u16 stype, const void *body, unsigned n) {
  struct sk_buff *skb = alloc_skb(400, 0); struct ieee80211_mgmt *m = skb_put_zero(skb, 24);
  m->frame_control = cpu_to_le16(IEEE80211_FTYPE_MGMT | stype); memcpy(m->da, STA, 6); memcpy(m->sa, AP, 6); memcpy(m->bssid, AP, 6); skb_put_data(skb, body, n); rx(skb, 0); }
static void beacon(void) {
  u8 b[200] = { 0 }; unsigned n = 12; b[0] = g_ms; b[1] = g_ms >> 8; b[2] = g_ms >> 16; b[8] = 100; b[10] = 0x11; b[11] = 4;
  b[n++] = 0; b[n++] = strlen(SSID); memcpy(b + n, SSID, strlen(SSID)); n += strlen(SSID);
  static const u8 r[] = { 1, 8, 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24 }; memcpy(b + n, r, sizeof r); n += sizeof r; memcpy(b + n, RSN, 22); n += 22;
  mgmt(IEEE80211_STYPE_BEACON, b, n); }
/* A multicast frame of the access point. It is decrypted when the radio has the same key at that index. */
static int mcast(int idx, u64 pn) {
  int before = delivered; struct sk_buff *skb = alloc_skb(200, 0); struct ieee80211_hdr *h = skb_put_zero(skb, 26);
  h->frame_control = cpu_to_le16(IEEE80211_FTYPE_DATA | IEEE80211_STYPE_QOS_DATA | IEEE80211_FCTL_FROMDS | IEEE80211_FCTL_PROTECTED);
  memset(h->addr1, 0xff, 6); memcpy(h->addr2, AP, 6); memcpy(h->addr3, AP, 6);
  u8 iv[8] = { pn, pn >> 8, 0, 0x20 | idx << 6, pn >> 16, pn >> 24, pn >> 32, pn >> 40 }; if (tkip) { iv[0] = pn >> 8; iv[1] = (iv[0] | 0x20) & 0x7f; iv[2] = pn; } skb_put_data(skb, iv, 8);
  skb_put_data(skb, "\xaa\xaa\x03\0\0\0\x08\x06" "ARP", 11);
  rx(skb, holds(idx, ap.gtk[idx]) ? RX_FLAG_DECRYPTED | RX_FLAG_MIC_STRIPPED | RX_FLAG_ICV_STRIPPED : 0);
  return delivered - before; }
static void eapol_in(const u8 *f, unsigned n, int encrypted) {
  struct sk_buff *skb = alloc_skb(700, 0); struct ieee80211_hdr *h = skb_put_zero(skb, 26);
  h->frame_control = cpu_to_le16(IEEE80211_FTYPE_DATA | IEEE80211_STYPE_QOS_DATA | IEEE80211_FCTL_FROMDS | (encrypted ? IEEE80211_FCTL_PROTECTED : 0));
  memcpy(h->addr1, STA, 6); memcpy(h->addr2, AP, 6); memcpy(h->addr3, AP, 6);
  skb_put_data(skb, "\xaa\xaa\x03\0\0\0\x88\x8e", 8); skb_put_data(skb, f, n);
  rx(skb, encrypted ? RX_FLAG_DECRYPTED | RX_FLAG_IV_STRIPPED | RX_FLAG_PN_VALIDATED : 0); }
static void aes_wrap(const u8 kek[16], const u8 *plain, unsigned n, u8 *out) {   /* RFC 3394 */
  uint32_t rk[44]; nw_aes128_expand(kek, rk); u8 a[8], b[16]; unsigned blocks = n / 8; memset(a, 0xa6, 8); memmove(out + 8, plain, n);
  for (int j = 0; j < 6; j++) for (unsigned i = 1; i <= blocks; i++) { memcpy(b, a, 8); memcpy(b + 8, out + i * 8, 8); nw_aes128_encrypt(rk, b, b);
    u64 t = (u64)blocks * j + i; memcpy(a, b, 8); for (int k = 0; k < 8; k++) a[k] ^= (u8)(t >> (56 - 8 * k)); memcpy(out + i * 8, b + 8, 8); }
  memcpy(out, a, 8); }
/* One EAPOL-Key frame. kd is wrapped with the KEK of ptk and the frame signed with its KCK; ptk 0: message 1. */
static unsigned frame(u8 *f, unsigned info, u64 rc, const u8 *nonce, u64 rsc, const u8 *ptk, const u8 *kd, unsigned n) {
  unsigned dlen = n ? n + 8 : 0, total = 99 + dlen; memset(f, 0, total); f[0] = 2; f[1] = 3; f[2] = (total - 4) >> 8; f[3] = total - 4; f[4] = 2; f[5] = info >> 8; f[6] = info;
  if (info & 8) f[8] = 16; for (int i = 0; i < 8; i++) f[9 + i] = rc >> (56 - 8 * i); if (nonce) memcpy(f + 17, nonce, 32);
  for (int i = 0; i < 6; i++) f[65 + i] = rsc >> 8 * i; f[97] = dlen >> 8; f[98] = dlen;
  if (n) aes_wrap(ptk + 16, kd, n, f + 99);
  if (ptk) { u8 h[20]; nw_hmac_sha1(ptk, 16, f, total, h); memcpy(f + 81, h, 16); }
  return total; }
static unsigned gtk_kde(u8 *kd, int idx, const u8 *key) { static const u8 t[] = { 0xdd, 0, 0, 0x0f, 0xac, 1 }; memcpy(kd, t, 6); kd[1] = KDE - 2; kd[6] = idx; kd[7] = 0; memcpy(kd + 8, key, GROUP); return KDE; }
static unsigned pad(u8 *kd, unsigned n) { kd[n] = 0xdd; return (n + 8) & ~7u; }
static void new_gtk(int idx) { arc4random_buf(ap.gtk[idx], 32); }
static void group_msg(int idx, u64 rc, u64 rsc) { u8 f[600], kd[64]; unsigned n = gtk_kde(kd, idx, ap.gtk[idx]); eapol_in(f, frame(f, 0x1382, rc, 0, rsc, ap.ptk, kd, n), 1); }
static void derive(const u8 *an, const u8 *sn, u8 *ptk) {
  u8 d[76]; memcpy(d, AP, 6); memcpy(d + 6, STA, 6); int a = memcmp(an, sn, 32) < 0; memcpy(d + 12, a ? an : sn, 32); memcpy(d + 44, a ? sn : an, 32);
  nw_prf(ap.pmk, 32, "Pairwise key expansion", d, 76, ptk, 384); }
static int mic_ok(const u8 *ptk) { u8 c[200], h[20]; memcpy(c, sent.frame, sent.n); memset(c + 81, 0, 16); nw_hmac_sha1(ptk, 16, c, sent.n, h); return !memcmp(h, sent.frame + 81, 16); }
static void msg1(unsigned info, int encrypted) { u8 f[600]; eapol_in(f, frame(f, info, ++ap.rc, ap.anonce, 0, 0, 0, 0), encrypted); }
static void msg3(int idx, u64 rsc, int encrypted) {
  u8 f[600], kd[72] = { 0 }; memcpy(kd, RSN, 22); unsigned n = pad(kd, 22 + gtk_kde(kd + 22, idx, ap.gtk[idx])); eapol_in(f, frame(f, 0x13ca, ++ap.rc, ap.anonce, rsc, ap.next, kd, n), encrypted); }

/* ---- the driver's operations ---- */
static void op_tx(struct ieee80211_hw *hw, struct ieee80211_tx_control *c, struct sk_buff *skb) {
  struct ieee80211_hdr *h = (void *)skb->data;
  if (ieee80211_is_auth(h->frame_control)) mgmt(IEEE80211_STYPE_AUTH, "\0\0\2\0\0\0", 6);
  else if (ieee80211_is_assoc_req(h->frame_control)) { const u8 *e = cfg80211_find_ie(WLAN_EID_RSN, skb->data + 28, skb->len - 28); CHECK(e && !memcmp(e, RSN, 22), "the ciphers we ask for"); mgmt(IEEE80211_STYPE_ASSOC_RESP, "\x11\x04\0\0\x01\xc0", 6); arc4random_buf(ap.anonce, 32); msg1(0x8a, 0); }
  else if (skb->protocol == cpu_to_be16(ETH_P_PAE)) {
    const u8 *k = skb->data + 34; sent.n = skb->len - 34; memcpy(sent.frame, k, sent.n); sent.info = k[5] << 8 | k[6]; sent.dlen = k[98]; sent.rc = be64(k + 9);
    CHECK(!ieee80211_has_protected(h->frame_control) == (C.state != NW_STA_UP), "encrypted on a live link, in the clear before");
    CHECK(sent.n == 99 + sent.dlen && k[3] == sent.n - 4, "length of an answer");
    if (skb->mark == nw_wifi_m4_cookie) { CHECK(sent.info == 0x30a && !sent.dlen, "only message 4 carries the cookie"); m4_pending = 1; } }
  kfree_skb(skb); }
static void op_none(void) {}
static int op_zero(void) { return 0; }
static struct { int n, mhz, names; char last[33]; } looked;   /* the last scan: how many channels, and the first; how many names, and the last */
static int op_scan(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_scan_request *rq) { looked.n = rq->req.n_channels; looked.mhz = looked.n ? rq->req.channels[0]->center_freq : 0;
  looked.names = rq->req.n_ssids; const struct cfg80211_ssid *s = &rq->req.ssids[looked.names - 1]; CHECK(!rq->req.ssids[0].ssid_len, "everybody is asked"); snprintf(looked.last, sizeof looked.last, "%.*s", s->ssid_len, s->ssid); return 0; }
static const struct ieee80211_ops ops = { .start = (void *)op_zero, .add_interface = (void *)op_zero, .hw_scan = (void *)op_scan, .cancel_hw_scan = (void *)op_none, .add_chanctx = (void *)op_zero,
  .remove_chanctx = (void *)op_none, .assign_vif_chanctx = (void *)op_zero, .unassign_vif_chanctx = (void *)op_none, .sta_state = (void *)op_zero, .link_info_changed = (void *)op_none,
  .vif_cfg_changed = (void *)op_none, .set_key = op_setkey, .tx = op_tx };
static void ack(int yes) { CHECK(m4_pending, "message 4 was sent"); m4_pending = 0; nw_sta_eapol_status(yes); }
static void spin(int ms) { while (ms--) { nw_sta_run(); lx_pump(); if (auto_ack && m4_pending) ack(1); if (!(g_ms % 100)) beacon(); g_ms++; } }
static void ev_scan(void) {} static void ev_conn(int r) { done = r; } static void ev_lost(int r) { lost++; } static void ev_rx(const u8 *e, size_t n) { delivered++; }

static void join(int mode) {
  nw_wifi_disconnect(); spin(5); nw_wifi_rekey = mode; for (int i = 0; i < 4; i++) CHECK(!slot[i].on, "slot %d empty after the link", i);
  memset(slot, 0, sizeof slot); beacon(); done = -1; lost = 0; auto_ack = 1; m4_pending = 0; new_gtk(1); new_gtk(2); new_gtk(3); ap.idx = 1; ap.rc = 100 + arc4random_uniform(1000);
  static int joins; if (joins++) nw_wifi_connect_pmk((const u8 *)SSID, strlen(SSID), 0, ap.pmk); else nw_wifi_connect((const u8 *)SSID, strlen(SSID), 0, PASS, strlen(PASS));
  spin(20); CHECK(sent.info == 0x10a && sent.dlen == 22 && !memcmp(sent.frame + 99, RSN, 22), "message 2 says the same ciphers as the association");
  memcpy(ap.snonce, sent.frame + 17, 32); derive(ap.anonce, ap.snonce, ap.next); CHECK(mic_ok(ap.next), "MIC of message 2");
  msg3(1, 50, 0); CHECK(sent.info == 0x30a && mic_ok(ap.next) && !slot[0].sets && !slot[1].sets, "message 4 before the keys"); spin(20);
  memcpy(ap.ptk, ap.next, 48);
  CHECK(done == NW_RES_OK && C.state == NW_STA_UP && slot[0].sets == 1 && slot[1].sets == 1 && !memcmp(slot[0].key, ap.ptk + 32, 16) && holds(1, ap.gtk[1]), "joined");
  CHECK(!mcast(1, 50) && mcast(1, 51) && !mcast(1, 51) && mcast(1, 60) && !mcast(1, 52) && !mcast(2, 900), "group frames start behind the RSC"); sent.info = 0; }
static void off(void) {
  join(0); new_gtk(2); group_msg(2, ++ap.rc, 7); CHECK(lost == 1 && C.state == NW_STA_IDLE && !sent.info && !slot[2].sets, "switch off: a group key ends the link");
  join(0); arc4random_buf(ap.anonce, 32); msg1(0x8a, 1); CHECK(!sent.info && !lost, "switch off: message 1 on a live link gets no answer"); }
#ifndef OLD
#define N(x) rekeys[Rekey##x]
static void group(void) {
  int base = N(Group), same = N(Same);
  join(1); CHECK(!C.pmk_kept && !be64(C.pmk), "the PMK is not kept");
  group_msg(2, ++ap.rc, 0x010203040506); CHECK(!lost && slot[2].sets == 1 && holds(2, ap.gtk[2]) && slot[1].sets == 1 && slot[0].sets == 1, "one new key at the other index");
  CHECK(sent.info == 0x302 && sent.rc == ap.rc && !sent.dlen && mic_ok(ap.ptk), "message 2 of 2");
  CHECK(mcast(1, 61) && !mcast(2, 0x010203040506) && mcast(2, 0x010203040507) && mcast(1, 62) && !mcast(1, 62), "old and new key count for themselves");
  /* the same key again: answered, not installed, counters stay */
  sent.info = 0; group_msg(2, ++ap.rc, 0); CHECK(sent.info == 0x302 && sent.rc == ap.rc && slot[2].sets == 1 && N(Same) == same + 1 && !mcast(2, 0x010203040507) && mcast(2, 0x010203040508), "repeated key");
  /* a replayed message, and one with a bad MIC, which must not move the counter */
  sent.info = 0; new_gtk(1); group_msg(1, ap.rc, 0); group_msg(1, ap.rc - 1, 0); CHECK(!sent.info && slot[1].sets == 1 && N(Replayed) >= 2, "replayed message");
  u8 f[600], kd[88]; unsigned n = gtk_kde(kd, 1, ap.gtk[1]), t = frame(f, 0x1382, ++ap.rc, 0, 5, ap.ptk, kd, n);
  for (unsigned i = 0; i < t; i++) for (int b = 0; b < 8; b += 7) { f[i] ^= 1 << b; eapol_in(f, t, 1); f[i] ^= 1 << b; }
  CHECK(!sent.info && slot[1].sets == 1 && !lost && N(BadMic) > 100, "every damaged byte is refused");
  /* short: each length in a buffer of just that size */
  for (unsigned i = 0; i < t; i++) { u8 *s = malloc(i ? i : 1); memcpy(s, f, i); handle_eapol(s, i, 1); free(s); }
  CHECK(!sent.info && slot[1].sets == 1 && !lost, "short messages");
  eapol_in(f, t, 1); CHECK(sent.info == 0x302 && slot[1].sets == 2 && !slot[1].clears && !lost && mcast(1, 6) && mcast(2, 0x010203040600), "the good one, over the key of two renewals ago");
  /* many in a row, reserved index and install bits, an IGTK entry and padding beside the key */
  for (int i = 0; i < 40; i++) { int idx = 2 - i % 2; new_gtk(idx); memset(kd, 0, sizeof kd); static const u8 igtk[] = { 0xdd, 28, 0, 0x0f, 0xac, 9, 4 }; memcpy(kd, igtk, 7); n = 30; n = pad(kd, n + gtk_kde(kd + n, idx, ap.gtk[idx]));
    eapol_in(f, frame(f, 0x1382 | (i & 7) << 4, ++ap.rc, 0, i, ap.ptk, kd, n), 1); CHECK(!lost && mcast(idx, i + 1) && !mcast(idx, i), "renewal %d", i); }
  CHECK(N(Group) == base + 42, "count %u", N(Group) - base);
  /* the index in use: old frames in the queue must not count for the new key */
  int cur = C.gtk_idx; new_gtk(cur); group_msg(cur, ++ap.rc, 0); CHECK(!lost && !mcast(cur, 1u << 30) && !mcast(cur, 1), "held"); g_ms += 100; CHECK(mcast(cur, 2) && mcast(cur, 3) && !mcast(cur, 3), "then from the RSC");
  char text[256]; CHECK(nw_wifi_rekey_text(text, sizeof text) < 200, "text"); printf("  %s\n", text);
  spin(9000); CHECK(!lost && C.state == NW_STA_UP, "the link stays"); }
static void group_failures(void) {
  u8 f[600], kd[80] = { 0 }; int failed = N(Failed);
#define DROPS(why, ...) do { join(1); __VA_ARGS__; CHECK(lost == 1 && C.state == NW_STA_IDLE && !sent.info && N(Failed) == ++failed && !C.gtk_key[1] && !C.gtk_key[2] && !slot[0].on && !slot[1].on && !slot[2].on, why); } while (0)
  DROPS("the radio refuses the key", fail_set = 1; group_msg(2, ++ap.rc, 0));
  DROPS("index 0", gtk_kde(kd, 0, ap.gtk[2]); eapol_in(f, frame(f, 0x1382, ++ap.rc, 0, 0, ap.ptk, kd, KDE), 1));
  DROPS("the same key at another index", gtk_kde(kd, 2, ap.gtk[1]); eapol_in(f, frame(f, 0x1382, ++ap.rc, 0, 0, ap.ptk, kd, KDE), 1); CHECK(!slot[2].sets, "not installed"));
  DROPS("no key", memset(kd, 0, KDE); kd[0] = 0xdd; eapol_in(f, frame(f, 0x1382, ++ap.rc, 0, 0, ap.ptk, kd, KDE), 1));
  DROPS("two keys", gtk_kde(kd, 2, ap.gtk[2]); gtk_kde(kd + KDE, 3, ap.gtk[3]); eapol_in(f, frame(f, 0x1382, ++ap.rc, 0, 0, ap.ptk, kd, 2 * KDE), 1));
  DROPS("a key of another length", gtk_kde(kd, 2, ap.gtk[2]); kd[1]--; eapol_in(f, frame(f, 0x1382, ++ap.rc, 0, 0, ap.ptk, kd, KDE), 1));
  DROPS("a key for the other cipher", tkip = !tkip; unsigned n = gtk_kde(kd, 2, ap.gtk[2]); tkip = !tkip; eapol_in(f, frame(f, 0x1382, ++ap.rc, 0, 0, ap.ptk, kd, n), 1));
  DROPS("an entry past the end", gtk_kde(kd, 2, ap.gtk[2]); kd[1]++; eapol_in(f, frame(f, 0x1382, ++ap.rc, 0, 0, ap.ptk, kd, KDE), 1));
  DROPS("wrapped with another key", gtk_kde(kd, 2, ap.gtk[2]); unsigned t = frame(f, 0x1382, ++ap.rc, 0, 0, ap.ptk, kd, KDE); f[110] ^= 1; memset(f + 81, 0, 16); u8 h[20]; nw_hmac_sha1(ap.ptk, 16, f, t, h); memcpy(f + 81, h, 16); eapol_in(f, t, 1));
  DROPS("no key data", eapol_in(f, frame(f, 0x1382, ++ap.rc, 0, 0, ap.ptk, 0, 0), 1));
  join(1); spin(20); CHECK(C.state == NW_STA_UP, "and it joins again");
  /* well signed, random key data of every length: no access outside the buffers, and either a drop or a good key */
  for (int i = 0; i < 3000; i++) { if (C.state != NW_STA_UP) join(1); u8 r[400]; unsigned n = 16 + 8 * arc4random_uniform(48); arc4random_buf(r, n); if (i & 1) { r[0] = 0xdd; r[1] = arc4random_uniform(30); r[2] = 0; r[3] = 0xf; r[4] = 0xac; r[5] = 1; }
    unsigned t = frame(f, 0x1382, ++ap.rc, 0, 0, ap.ptk, r, n); u8 *s = malloc(t); memcpy(s, f, t); handle_eapol(s, t, 1); free(s); } }
static void start_pairwise(void) {
  arc4random_buf(ap.anonce, 32); sent.info = 0; msg1(0x28a, 1); CHECK(sent.info == 0x30a && sent.dlen == 22 && !m4_pending, "message 2, not taken for message 4"); memcpy(ap.snonce, sent.frame + 17, 32); derive(ap.anonce, ap.snonce, ap.next); CHECK(mic_ok(ap.next) && !mic_ok(ap.ptk), "signed with the new key"); }
static void pairwise(void) {
  int pairs = N(Pair), same = N(Same), plain = N(Plain);
  join(1); arc4random_buf(ap.anonce, 32); msg1(0x8a, 1); CHECK(!sent.info && !lost, "only group keys allowed");
  join(3); auto_ack = 0; CHECK(C.pmk_kept, "PMK kept");
  arc4random_buf(ap.anonce, 32); msg1(0x8a, 0); CHECK(!sent.info && N(Plain) == plain + 1 && C.hs_stage == 4, "message 1 in the clear"); ap.rc--;
  start_pairwise(); u8 first[32]; memcpy(first, ap.snonce, 32);
  sent.info = 0; msg1(0x28a, 1); CHECK(sent.info == 0x30a && !memcmp(sent.frame + 17, first, 32), "repeated message 1: the same nonce");
  sent.info = 0; group_msg(2, ++ap.rc, 0); CHECK(sent.info == 0x302 && mic_ok(ap.ptk) && slot[2].sets == 1, "a group key meanwhile, still under the old key");
  u8 good[48]; memcpy(good, ap.next, 48); ap.next[0] ^= 1; sent.info = 0; msg3(2, 0, 1); memcpy(ap.next, good, 48); CHECK(!sent.info && C.hs_stage == 1 && !lost, "message 3 with a bad MIC"); ap.rc--;
  msg3(2, 0, 1); CHECK(sent.info == 0x30a && !sent.dlen && mic_ok(ap.next) && m4_pending && slot[0].sets == 1 && slot[2].sets == 1 && N(Same) == same + 1, "message 4, no key yet, group key not installed again");
  ack(0); spin(150); CHECK(slot[0].sets == 1, "not acknowledged: no key"); sent.info = 0; msg3(2, 0, 1); CHECK(sent.info == 0x30a && m4_pending && slot[0].sets == 1, "message 4 again");
  ack(1); spin(1); CHECK(slot[0].sets == 2 && !slot[0].clears && !memcmp(slot[0].key, ap.next + 32, 16) && C.hs_stage == 4 && N(Pair) == pairs + 1 && !lost, "replaced in one step, once"); spin(300); CHECK(slot[0].sets == 2, "once");
  sent.info = 0; msg3(2, 0, 1); CHECK(!sent.info && slot[0].sets == 2, "a late message 3 changes nothing");
  new_gtk(1); group_msg(1, ap.rc + 5, 0); CHECK(!sent.info && !lost && slot[1].sets == 1, "the old key signs nothing any more"); memcpy(ap.ptk, ap.next, 48); ap.rc += 5; group_msg(1, ap.rc, 0); CHECK(sent.info == 0x302 && mic_ok(ap.ptk) && slot[1].sets == 2, "the new one does");
  /* again, with a new group key inside, started over by the access point after message 4 */
  start_pairwise(); new_gtk(2); msg3(2, 9, 1); CHECK(slot[2].sets == 2 && !mcast(2, 9) && mcast(2, 10) && m4_pending, "group key in message 3"); m4_pending = 0; unsigned old = nw_wifi_m4_cookie;
  start_pairwise(); CHECK(old != nw_wifi_m4_cookie && C.hs_stage == 1, "a new handshake does not wait for the old message 4"); msg3(2, 9, 1); CHECK(slot[2].sets == 2, "not twice"); ack(1); spin(1); memcpy(ap.ptk, ap.next, 48); CHECK(slot[0].sets == 3 && !memcmp(slot[0].key, ap.ptk + 32, 16) && !lost, "done");
  /* the access point gives up before message 3 */
  start_pairwise(); spin(8200); CHECK(!lost && C.hs_stage == 4 && !be64(C.next_ptk) && slot[0].sets == 3, "the old key stays"); sent.info = 0; group_msg(1, ++ap.rc, 0); CHECK(sent.info == 0x302, "and works");
  start_pairwise(); msg3(2, 9, 1); spin(7000); CHECK(!lost, "waits"); spin(1300); CHECK(lost == 1 && C.state == NW_STA_IDLE, "message 4 never acknowledged: join again"); m4_pending = 0;
  join(3); auto_ack = 0; start_pairwise(); msg3(1, 9, 1); fail_set = 1; ack(1); spin(1); CHECK(lost == 1 && !slot[0].on, "the radio refuses the pairwise key");
  join(3); auto_ack = 0; start_pairwise(); fail_set = 1; new_gtk(2); msg3(2, 9, 1); CHECK(lost == 1 && !m4_pending, "the radio refuses the group key of message 3");
  join(3); start_pairwise(); nw_wifi_disconnect(); spin(5); join(3); start_pairwise(); msg3(1, 9, 1); spin(5); CHECK(!lost && slot[0].sets == 2, "a leave in the middle leaves nothing behind");
  join(1); nw_wifi_rekey = 3; arc4random_buf(ap.anonce, 32); msg1(0x8a, 1); CHECK(lost == 1, "allowed only after the join: no PMK, join again"); }
static void provoke(void) {
  join(3); int groups = N(Group);
  nw_wifi_rekey_test = 1; spin(2); CHECK(slot[2].sets == 1 && slot[1].sets == 1 && !sent.info && !lost && N(Group) == groups + 1 && C.gtk_idx == 1, "made-up key beside the real one, nothing sent");
  CHECK(mcast(1, 70), "the real one still counts"); group_msg(2, ++ap.rc, 3); CHECK(sent.info == 0x302 && slot[2].sets == 2 && mcast(2, 4) && !lost, "the real renewal replaces it");
  nw_wifi_rekey_test = 2; spin(2); CHECK(sent.info == 0xb02 && !sent.dlen && mic_ok(ap.ptk) && !m4_pending, "request for a group key"); u64 rc = sent.rc;
  nw_wifi_rekey_test = 3; spin(2); CHECK(sent.info == 0xb0a && sent.rc > rc && mic_ok(ap.ptk) && !m4_pending, "request for a handshake");
  nw_wifi_disconnect(); spin(5); sent.info = 0; nw_wifi_rekey_test = 2; spin(2); CHECK(!sent.info, "only on a live link"); nw_wifi_scrub(); }
#endif
/* What stays refused: broadcasts in WEP or without a cipher, and a network that has nothing better than TKIP for our own frames. */
static void refused(void) {
  static const struct { int group, pair, key; } bad[] = { { 1, 4, 2 }, { 5, 4, 2 }, { 0, 4, 2 }, { 7, 4, 2 }, { 2, 2, 2 }, { 4, 2, 2 }, { 2, 5, 2 }, { 2, 4, 1 }, { 2, 4, 8 } };
  u8 good[22]; memcpy(good, RSN, 22);
  for (unsigned i = 0; i < ARRAY_SIZE(bad); i++) { nw_wifi_disconnect(); spin(5); RSN[7] = bad[i].group; RSN[13] = bad[i].pair; RSN[19] = bad[i].key; g_nbss = 0; beacon(); done = -1; sent.info = 0;
    nw_wifi_connect_pmk((const u8 *)SSID, strlen(SSID), 0, ap.pmk); spin(20); CHECK(done == NW_RES_UNSUPPORTED && !sent.info && C.state == NW_STA_IDLE, "ciphers %d %d %d: %d", bad[i].group, bad[i].pair, bad[i].key, done); }
  memcpy(RSN, good, 22); g_nbss = 0; }

int main(void) {
  lx_plat = &plat; lx_root_init();
  static struct ieee80211_supported_band band; static struct ieee80211_channel ch[2]; static struct ieee80211_rate rates[12]; static const int br[12] = { 10, 20, 55, 110, 60, 90, 120, 180, 240, 360, 480, 540 };
  for (int i = 0; i < 12; i++) rates[i].bitrate = br[i]; ch[0].center_freq = 2412; ch[1].center_freq = 2437; ch[0].freq_offset = ch[1].freq_offset = 0;
  band.channels = ch; band.n_channels = 2; band.bitrates = rates; band.n_bitrates = 12;
  struct ieee80211_hw *hw = ieee80211_alloc_hw_nm(64, &ops, "t"); hw->wiphy->bands[NL80211_BAND_2GHZ] = &band; hw->sta_data_size = 64; hw->vif_data_size = 64; hw->chanctx_data_size = 16;
  memcpy(hw->wiphy->perm_addr, STA, 6); struct nw_wifi_events ev = { ev_scan, ev_conn, ev_lost, ev_rx }; nw_wifi_set_events(&ev);
  nw_pbkdf2_sha1(PASS, strlen(PASS), (const u8 *)SSID, strlen(SSID), 4096, ap.pmk, 32);
  nw_sta_ready(hw); spin(5); beacon(); nw_sta_scan_done(false);
#define RUN(t) do { int c = checks; t(); printf("PASS %s %-15s %d checks\n", tkip ? "TKIP" : "CCMP", #t, checks - c); } while (0)
  for (tkip = 0; tkip < 2; tkip++) {
    nw_wifi_disconnect(); spin(5); RSN[7] = tkip ? 2 : 4; g_nbss = 0;
    RUN(off);
#ifndef OLD
    RUN(group); RUN(group_failures); RUN(pairwise); RUN(provoke);
#endif
    RUN(refused); }
  return 0; }
