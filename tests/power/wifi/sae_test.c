// SPDX-License-Identifier: BSD-2-Clause-Patent
/* WPA3-Personal: the station of the driver, as built, against a made-up access point that does its own side of SAE, with protected management frames. The sums on both
 * sides are those of Opd2515Sae.h: that they are the right ones is shown by the vectors below and by sae_maths.py, which works everything out by itself. */
#include <linux/types.h>
static unsigned g_freq = 2437; static const unsigned char *HERE;
static unsigned wears(unsigned char *b); struct ieee80211_hdr; struct sk_buff; static int on_air(struct ieee80211_hdr *h, struct sk_buff *skb); static void heard_line(const char *s);
#include "sae.inc"
static char lines[1 << 20]; static void heard_line(const char *s) { strlcat(lines, s, sizeof lines); strlcat(lines, "\n", sizeof lines); }

/* ---- the access point ---- */
enum { Sae = 1, Mixed = 2, Wpa2 = 3 };
enum { NoTrick, Reflects, OffCurve, SmallScalar, BigScalar, OtherGroup, OtherStatus, Short, Tricks };
static const u8 RsnSae[] = { 48, 26, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 8, 0xcc, 0, 0, 0, 0, 0x0f, 0xac, 6 };
static const u8 RsnMixed[] = { 48, 30, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4, 2, 0, 0, 0x0f, 0xac, 2, 0, 0x0f, 0xac, 8, 0x8c, 0, 0, 0, 0, 0x0f, 0xac, 6 };
static const u8 OurRsn[] = { 48, 26, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 8, 0xc0, 0, 0, 0, 0, 0x0f, 0xac, 6 };
static struct {
  int kind, h2e, padding;                         /* what its beacons say */
  int tokens, token_len, quiet, trick, tricks, refuses, comeback; u32 comeback_tu;   /* quiet: 1 after a commit, 2 after a confirm, 4 after the association */
  const char *pass; int honest;                   /* 0: does not notice a wrong password, only we can */
  u64 room[SaeWords]; int open; u8 pmk[32], first[96]; unsigned commits, confirms, assocs, number; u64 commit_at[40], assoc_at[8];
  u8 said[256]; unsigned said_len;                /* the last association request, from the capabilities on */
  u8 igtk[2][16]; u64 pn; } it;
static struct { unsigned n, count, plain; u16 fc; u8 body[64]; u64 pn; } robust;   /* the station's last goodbye or action frame, taken apart */
static const u8 *more_of_it(void) { return it.h2e == 2 ? (const u8 *)"\xf4\x01\x40" : (const u8 *)"\xf4\x01\x20"; }
static unsigned rsn_of_it(u8 *b) { const int m = it.kind == Mixed; if (it.kind == Wpa2) { memcpy(b, RSN, 22); return 22; } memcpy(b, m ? RsnMixed : RsnSae, m ? 32 : 28); return m ? 32 : 28; }
static unsigned wears(u8 *b) {
  unsigned n = rsn_of_it(b); for (int i = 0; i < it.padding; i++) { b[n++] = 221; b[n++] = 98; memset(b + n, 0x5a, 98); n += 98; }
  if (it.h2e) { memcpy(b + n, more_of_it(), 3); n += 3; } return n; }
static void auth(unsigned step, unsigned status, const u8 *more, unsigned n) { u8 b[260] = { 3, 0, step, 0, status, 0 }; memcpy(b + 6, more, n); mgmt(IEEE80211_STYPE_AUTH, b, 6 + n); }
static void its_commit(void) { u8 f[SaeFrame]; unsigned n = nw_sae_commit(it.room, f); CHECK(n == 128, "its commit"); mgmt(IEEE80211_STYPE_AUTH, f + 24, n - 24); }
static void bad_commit(int trick, const u8 *ours) {
  u8 f[SaeFrame], b[98]; nw_sae_commit(it.room, f); memcpy(b, f + 30, 98); unsigned status = it.h2e == 1 ? 126 : 0, n = 98;
  if (trick == Reflects) memcpy(b + 2, ours, 96); if (trick == OffCurve) b[97] ^= 1; if (trick == SmallScalar) { memset(b + 2, 0, 32); b[33] = 1; }
  if (trick == BigScalar) memset(b + 2, 0xff, 32); if (trick == OtherGroup) b[0] = 20; if (trick == OtherStatus) status = 126 - status; if (trick == Short) n = 97;
  auth(1, status, b, n); }
static void heard_auth(const u8 *b, unsigned n) {
  CHECK(b[0] == 3 && !b[1] && !b[3] && !b[5] && n >= 6, "SAE"); const int h2e = it.h2e == 1;
  if (b[2] == 1) {
    CHECK(b[4] == (h2e ? 126 : 0) && b[6] == 19 && !b[7], "commit: status %d, group %d", b[4], b[6]); it.commit_at[it.commits++ % 40] = g_ms;
    const unsigned got = n - 8 - 96; const u8 *sums = b + 8 + (h2e ? 0 : got), *token = h2e ? sums + 96 + 3 : b + 8;
    if (it.commits == 1) { CHECK(!got, "no token yet"); memcpy(it.first, sums, 96); } CHECK(!memcmp(it.first, sums, 96), "always the same commit");
    if (it.quiet & 1) return;
    if (it.tokens) { u8 t[80], *p = t; *p++ = 19; *p++ = 0; if (h2e) { *p++ = 255; *p++ = 1 + it.token_len; *p++ = 93; } for (int i = 0; i < it.token_len; i++) *p++ = 0xc0 + i;
      it.tokens--; auth(1, 76, t, p - t); return; }
    if (it.token_len) { CHECK(got == it.token_len + (h2e ? 3u : 0u) && (!h2e || (sums[96] == 255 && sums[97] == 1 + it.token_len && sums[98] == 93)), "a token of %u bytes", got); for (int i = 0; i < it.token_len; i++) CHECK(token[i] == 0xc0 + i, "its token"); }
    else CHECK(!got, "no token asked for");
    if (!it.open) { it.open = 1; CHECK(nw_sae_begin(it.room, HERE, STA, (const u8 *)SSID, strlen(SSID), it.pass, strlen(it.pass), h2e), "its exchange"); }
    u8 f[24 + 6 + 98] = { 0xb0 }; memcpy(f + 24, b, 8); memcpy(f + 32, sums, 96);
    if (it.tricks) { it.tricks--; bad_commit(it.trick, sums); return; }
    if (it.refuses) { auth(1, it.refuses, (const u8 *)"\x13", 2); return; }
    CHECK(nw_sae_heard_commit(it.room, f, sizeof f) == SaeCommitted, "our commit"); its_commit(); return; }
  CHECK(b[2] == 2 && !b[4] && n == 6 + 34, "confirm of %u bytes", n); const unsigned number = b[6] | b[7] << 8; it.confirms++; CHECK(number > it.number, "confirm %u after %u", number, it.number); it.number = number;
  CHECK(it.open, "a confirm before its commit"); if (it.quiet & 2) return;
  u8 f[64] = { 0xb0 }, c[SaeFrame]; memcpy(f + 24, b, n); const int right = nw_sae_heard_confirm(it.room, f, sizeof f) == SaeConfirmed;
  if (!right && it.honest) { auth(2, it.honest, 0, 0); return; }
  nw_sae_pmk(it.room, it.pmk); nw_sae_confirm(it.room, c); mgmt(IEEE80211_STYPE_AUTH, c + 24, 40); }
static unsigned frame8(u8 *f, unsigned info, u64 rc, const u8 *nonce, u64 rsc, const u8 *ptk, const u8 *kd, unsigned n) {
  unsigned total = frame(f, info, rc, nonce, rsc, ptk, kd, n); if (ptk) { u8 m[16]; memset(f + 81, 0, 16); nw_aes_cmac(ptk, 0, 0, f, total, m); memcpy(f + 81, m, 16); } return total; }
static int mic8(const u8 *ptk) { u8 c[200], m[16]; memcpy(c, sent.frame, sent.n); memset(c + 81, 0, 16); nw_aes_cmac(ptk, 0, 0, c, sent.n, m); return !memcmp(m, sent.frame + 81, 16); }
static void first8(unsigned info, int encrypted) { u8 f[600]; eapol_in(f, frame8(f, info, ++ap.rc, ap.anonce, 0, 0, 0, 0), encrypted); }
static unsigned igtk_kde(u8 *kd, int id, u64 pn) { static const u8 t[] = { 0xdd, 28, 0, 0x0f, 0xac, 9 }; memcpy(kd, t, 6); kd[6] = id; kd[7] = 0; for (int i = 0; i < 6; i++) kd[8 + i] = pn >> 8 * i; memcpy(kd + 14, it.igtk[id & 1], 16); return 30; }
static struct { int no_more, other_more, igtk_len, igtk_id, two; } spoil;
static void third8(int idx, int id, u64 pn, int encrypted) {
  u8 f[700], kd[200] = { 0 }; unsigned n = rsn_of_it(kd); n += gtk_kde(kd + n, idx, ap.gtk[idx]);
  if (it.h2e && !spoil.no_more) { memcpy(kd + n, more_of_it(), 3); n += 3; } if (spoil.other_more) { memcpy(kd + n, "\xf4\x01\x60", 3); n += 3; }
  for (int k = 0; k <= spoil.two; k++) { u8 *k0 = kd + n; n += igtk_kde(kd + n, id, pn); if (spoil.igtk_len) k0[1] = spoil.igtk_len, n += spoil.igtk_len - 28; if (spoil.igtk_id) k0[6] = spoil.igtk_id, k0[7] = spoil.igtk_id >> 8; }
  eapol_in(f, frame8(f, 0x13c8, ++ap.rc, ap.anonce, 0, ap.next, kd, pad(kd, n)), encrypted); }
static void group8(int idx, int id, u64 pn) { u8 f[600], kd[120] = { 0 }; unsigned n = gtk_kde(kd, idx, ap.gtk[idx]); if (id) n += igtk_kde(kd + n, id, pn); eapol_in(f, frame8(f, 0x1380, ++ap.rc, 0, 7, ap.ptk, kd, pad(kd, n)), 1); }
static const u8 *element(const u8 *b, unsigned n, u8 id) { return cfg80211_find_ie(id, b + 4, n - 4); }
static int on_air(struct ieee80211_hdr *h, struct sk_buff *skb) {
  const u8 *b = skb->data + 24; unsigned n = skb->len - 24;
  if (skb->mark == 1) return 1;
  if (ieee80211_is_deauth(h->frame_control) || ieee80211_is_action(h->frame_control)) {
    const int keys = slot[0].on && it.kind == Sae; robust.count++; CHECK(!memcmp(h->addr1, HERE, 6) && !memcmp(h->addr3, HERE, 6) && !memcmp(h->addr2, STA, 6), "to it");
    CHECK(!ieee80211_has_protected(h->frame_control) == !keys && IEEE80211_SKB_CB(skb)->control.hw_key == (keys ? C.ptk_key : 0), "protected as soon as there are keys, and only then");
    if (keys) { const u64 pn = b[0] | b[1] << 8 | (u64)b[4] << 16 | (u64)b[5] << 24; CHECK(n > 8 && !b[2] && b[3] == 0x20 && !b[6] && !b[7], "its number"); CHECK(pn == robust.pn + 1, "number %llu after %llu", pn, robust.pn); robust.pn = pn; b += 8; n -= 8; } else robust.plain++;
    CHECK(skb->tail + 8 <= skb->end, "room for the check"); CHECK(n <= sizeof robust.body, "short"); robust.fc = le16_to_cpu(h->frame_control) & 0xfc; robust.n = n; memcpy(robust.body, b, n); return 1; }
  if (ieee80211_is_assoc_req(h->frame_control)) { it.said_len = n; memcpy(it.said, b, n); }
  if (it.kind != Sae) return 0;
  if (ieee80211_is_auth(h->frame_control)) { CHECK(skb->mark == 5 && !memcmp(h->addr1, HERE, 6) && !memcmp(h->addr3, HERE, 6), "to it"); heard_auth(b, n); return 1; }
  if (ieee80211_is_assoc_req(h->frame_control)) {
    it.assoc_at[it.assocs++ % 8] = g_ms; const u8 *e = element(b, n, 48), *x = element(b, n, 244);
    CHECK(C.sta->mfp && b[0] & 0x10 && e && !memcmp(e, OurRsn, 28), "what we ask for"); CHECK(it.h2e == 1 ? x && !memcmp(x, "\xf4\x01\x20", 3) : !x, "the hashed point only when it was used"); CHECK(!C.sae.room[0] && !memcmp(C.sae.room, C.sae.room + 1, sizeof C.sae.room - 8), "nothing is left of the exchange");
    if (it.comeback) { it.comeback--; u8 r[13] = { 0x11, 4, 30, 0, 1, 0xc0, 56, 5, 3, it.comeback_tu, it.comeback_tu >> 8, it.comeback_tu >> 16, it.comeback_tu >> 24 }; mgmt(IEEE80211_STYPE_ASSOC_RESP, r, 13); return 1; }
    mgmt(IEEE80211_STYPE_ASSOC_RESP, "\x11\x04\0\0\x01\xc0", 6); if (it.quiet & 4) return 1; arc4random_buf(ap.anonce, 32); first8(0x88, 0); return 1; }
  if (skb->protocol != cpu_to_be16(ETH_P_PAE)) return 0;
  const u8 *k = skb->data + 34; sent.n = skb->len - 34; memcpy(sent.frame, k, sent.n); sent.info = k[5] << 8 | k[6]; sent.dlen = k[98]; sent.rc = be64(k + 9);
  CHECK(!ieee80211_has_protected(h->frame_control) == (C.state != NW_STA_UP), "encrypted on a live link");
  if (skb->mark == nw_wifi_m4_cookie) { CHECK(sent.info == 0x308 && !sent.dlen, "only message 4 carries the cookie: %x", sent.info); m4_pending = 1; } else CHECK(sent.info != 0x308 || sent.dlen, "message 4 carries it"); return 1; }

/* ---- a network, and a join ---- */
static void network(int kind, int h2e) { nw_wifi_disconnect(); spin(5); g_nbss = 0; memset(&it, 0, sizeof it); memset(&robust, 0, sizeof robust); memset(&spoil, 0, sizeof spoil); memset(slot, 0, sizeof slot); memset(&sent, 0, sizeof sent); HERE = AP;
  it.kind = kind; it.h2e = h2e; it.pass = PASS; it.honest = 15; arc4random_buf(it.igtk, sizeof it.igtk); done = -1; lost = 0; auto_ack = 1; m4_pending = 0; nw_wifi_rekey = 1; for (int i = 1; i < 4; i++) new_gtk(i); ap.rc = 100; g_freq = 2437; beacon(); }
static void ask(void) { memset(&robust, 0, sizeof robust); it.open = it.commits = it.confirms = it.number = it.assocs = 0; done = -1; lost = 0; nw_wifi_connect((const u8 *)SSID, strlen(SSID), 0, PASS, strlen(PASS)); spin(5); }
static void second8(void) { const unsigned more = it.h2e == 1 ? 3 : 0; CHECK(sent.info == 0x108 && sent.dlen == 28 + more && !memcmp(sent.frame + 99, OurRsn, 28) && !memcmp(sent.frame + 127, "\xf4\x01\x20", more), "message 2 says the same as the association: %x, %u bytes", sent.info, sent.dlen);
  memcpy(ap.snonce, sent.frame + 17, 32); nw_sae_ptk(it.pmk, HERE, STA, ap.anonce, ap.snonce, ap.next); CHECK(mic8(ap.next), "MIC of message 2"); }
static void keys8(void) { second8(); third8(1, 4, 20, 0); CHECK(sent.info == 0x308 && mic8(ap.next) && !slot[0].sets && !slot[1].sets, "message 4 before the keys: %x", sent.info); memcpy(ap.ptk, ap.next, 48); spin(20); }
static void joined8(void) { keys8(); CHECK(done == NW_RES_OK && C.state == NW_STA_UP && C.secure && slot[0].sets == 1 && slot[1].sets == 1 && !memcmp(slot[0].key, ap.ptk + 32, 16) && holds(1, ap.gtk[1]), "joined: %d", done); sent.info = 0; }
static void link8(int h2e) { network(Sae, h2e); ask(); CHECK(it.commits == 1 && it.confirms == 1 && it.assocs == 1, "one exchange"); joined8(); }
static void ends(int result, const char *how) { CHECK(done == result && C.state == NW_STA_IDLE && !C.sta && !slot[0].on && !slot[1].on, "%s: %d", how, done); for (const u64 *p = C.sae.room; p < C.sae.room + SaeWords; p++) CHECK(!*p, "nothing is left of the exchange"); }

/* A management frame of the access point with the pairwise key, as the radio hands it on: packet number and check still in it. */
static void its(u16 stype, const void *body, unsigned n, u64 pn, u32 flags) {
  struct sk_buff *skb = alloc_skb(400, 0); struct ieee80211_mgmt *m = skb_put_zero(skb, 24); m->frame_control = cpu_to_le16(IEEE80211_FTYPE_MGMT | stype | IEEE80211_FCTL_PROTECTED); memcpy(m->da, STA, 6); memcpy(m->sa, HERE, 6); memcpy(m->bssid, HERE, 6);
  const u8 iv[8] = { pn, pn >> 8, 0, 0x20, pn >> 16, pn >> 24, pn >> 32, pn >> 40 }; skb_put_data(skb, iv, 8); skb_put_data(skb, body, n); memset(skb_put(skb, 8), 0xee, 8); rx(skb, flags); }
/* One for everybody, with the element that proves it. wrong: 1 the check, 2 the kind of frame after it was made, 3 the element is cut off. */
static void to_all(u16 stype, int id, u64 pn, const u8 *key, int wrong) {
  struct sk_buff *skb = alloc_skb(400, 0); struct ieee80211_mgmt *m = skb_put_zero(skb, 24); m->frame_control = cpu_to_le16(IEEE80211_FTYPE_MGMT | stype); memset(m->da, 0xff, 6); memcpy(m->sa, HERE, 6); memcpy(m->bssid, HERE, 6); skb_put_data(skb, "\x03\0", 2);
  u8 e[18] = { 76, 16, id, id >> 8, pn, pn >> 8, pn >> 16, pn >> 24, pn >> 32, pn >> 40 }, aad[20], mac[16]; skb_put_data(skb, e, 18); memcpy(aad, skb->data, 2); memcpy(aad + 2, skb->data + 4, 18); nw_aes_cmac(key, aad, 20, skb->data + 24, 20, mac); memcpy(skb->data + 24 + 12, mac, 8);
  skb->data[1] |= 0x38; skb->data[22] = 0x50; if (wrong == 1) skb->data[24 + 12] ^= 1; if (wrong == 2) m->frame_control ^= cpu_to_le16(IEEE80211_STYPE_DEAUTH ^ IEEE80211_STYPE_DISASSOC); if (wrong == 3) skb_trim(skb, 26); rx(skb, 0); }

/* ---- the tests ---- */
/* Vectors of others: RFC 4493; and what the OPPO port took from wpa_supplicant's tests and worked out with OpenSSL (its tests/wifi_host_test.cpp). */
static int is_hex(const u8 *b, const char *hex) { for (; *hex; hex += 2, b++) { unsigned v; sscanf(hex, "%2x", &v); if (v != *b) return 0; } return 1; }
static void vectors(void) {
  static const u8 key[] = { 0x2b, 0x7e, 0x15, 0x16, 0x28, 0xae, 0xd2, 0xa6, 0xab, 0xf7, 0x15, 0x88, 0x09, 0xcf, 0x4f, 0x3c }; u8 msg[64], mac[16];
  for (int i = 0; i < 64; i++) { unsigned v; sscanf("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e5130c81c46a35ce411e5fbc1191a0a52eff69f2445df4f9b17ad2b417be66c3710" + 2 * i, "%2x", &v); msg[i] = v; }
  static const struct { unsigned n; const char *mac; } c[] = { { 0, "bb1d6929e95937287fa37d129b756746" }, { 16, "070a16b46b4d4144f79bdd9dd04a287c" }, { 40, "dfa66747de9ae63030ca32611497c827" }, { 64, "51f0bebf7e3b9d92fc49741779363cfe" } };
  for (unsigned i = 0; i < 4; i++) for (unsigned cut = 0; cut <= c[i].n; cut++) CHECK(!nw_aes_cmac(key, msg, cut, msg + cut, c[i].n - cut, mac) && is_hex(mac, c[i].mac), "CMAC of %u bytes, cut at %u", c[i].n, cut);
  /* messages 2 and 4 of our own code, with and without the hashed point, and the MIC of a message 3 */
  static const u8 sta[6] = { 0, 9, 0x5b, 0x66, 0xec, 0x1e }, net[6] = { 0, 0x0b, 0x6b, 0xd9, 2, 0x46 };
  for (int h2e = 0; h2e < 2; h2e++) { network(Sae, h2e); it.quiet = 4; ask(); CHECK(C.state == NW_STA_KEYS && C.sae.on, "waits for message 1"); memcpy(g_vif->addr, sta, 6); memcpy(C.ap.bssid, net, 6); for (int i = 0; i < 32; i++) { C.pmk[i] = i; ap.anonce[i] = 0x30 + i; }
    u8 f[600]; frame8(f, 0x88, 1, ap.anonce, 0, 0, 0, 0); f[3] = 117; f[98] = 22; memcpy(f + 99, "\xdd\x14\0\x0f\xac\x04", 6); memset(f + 105, 0, 16); counted = 1; handle_eapol(f, 121, 0); counted = 0;
    CHECK(sent.n == 127u + 3 * h2e && is_hex(sent.frame + 81, h2e ? "f20803947cb53a3a5c081f5724fe8f62" : "c55228aed7aa5b4e6b365987f5dca5a9"), "message 2 of %u bytes", sent.n);
    static const u8 third[] = { 2, 3, 0, 0x7f, 2, 0x13, 0xc8, 0, 0x10, 0, 0, 0, 0, 0, 0, 0, 2, 0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x3b, 0x3c, 0x3d, 0x3e, 0x3f, 0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x4b, 0x4c, 0x4d, 0x4e, 0x4f,
      [81] = 0x93, 0x55, 0xef, 0x04, 0xb3, 0x1a, 0xdf, 0x35, 0x6c, 0xf9, 0x00, 0x6a, 0x60, 0xfc, 0xad, 0x6c, 0x00, 0x20, 0x78, 0x1a, 0x1f, 0x76, 0x23, 0x84, 0xa5, 0x2f, 0xe8, 0x45, 0xd8, 0x2b, 0xd5, 0x58, 0xaa, 0xc2, 0xe3, 0x88, 0x7a, 0xb0, 0x08, 0x0c, 0xa8, 0x08, 0x36, 0x54, 0x3f, 0x82, 0xd9, 0x1a, 0xb0, 0x9d };
    u8 copy[131], got[20], plain[24]; CHECK(sizeof third == 131, "%zu", sizeof third); memcpy(copy, third, 131); memset(copy + 81, 0, 16); CHECK(!mic_of(C.ptk, copy, 131, got) && !memcmp(got, third + 81, 16), "MIC of a message 3");
    CHECK(!nw_aes_unwrap(C.ptk + 16, third + 99, 32, plain) && plain[8] == 0 && plain[23] == 15, "and its key"); reply(C.ptk, 0x030a, third + 9, 0); CHECK(is_hex(sent.frame + 81, "3323d94f7dacbbc6ed171e59625fce04"), "message 4"); m4_pending = 0; memcpy(g_vif->addr, STA, 6); memcpy(C.ap.bssid, AP, 6); } }
static void joins8(void) {
  for (int h2e = 0; h2e < 3; h2e++) for (int five = 0; five < 2; five++) {   /* 2: its second element says something else */
    network(Sae, h2e); if (five) { g_nbss = 0; g_freq = 5765; beacon(); } ask(); joined8(); CHECK(C.sta->mfp && !memcmp(it.said + 4, "\0\7made-up", 9) && !lost, "a protected link");
    CHECK(!mcast(1, 7 * 0) && mcast(1, 51) && !mcast(1, 51), "group frames"); for (int i = 0; i < 32; i++) CHECK(!C.pmk[i] && !C.gtk[i], "the keys that are done with are gone");
    CHECK(!robust.count, "nothing said so far"); nw_wifi_disconnect(); spin(5); CHECK(robust.count == 1 && !robust.plain && robust.fc == IEEE80211_STYPE_DEAUTH && robust.n == 2 && robust.body[0] == 3, "a protected goodbye"); }
  network(Sae, 1); it.padding = 4; g_nbss = 0; beacon(); CHECK(g_bss[0].ie_len == IE_MAX && !find_ie(g_bss[0].ie, IE_MAX, 244) && g_bss[0].rsnxe[2] == 0x20, "a long beacon: the second element lies behind what we keep"); ask(); joined8(); nw_wifi_disconnect(); spin(5);
  for (int i = 0; i < 12; i++) { char p[64]; memset(p, 'a' + i, 63); p[63] = 0; const int n = i < 2 ? 8 : 5 * i + 8; p[n] = 0; PASS = p; link8(i & 1); PASS = "not a real one"; }   /* the point is found after another number of rounds */ }
static void tokens(void) {
  for (int h2e = 0; h2e < 2; h2e++) { static const int len[] = { 1, 8, 32, 64 };
    for (int i = 0; i < 4; i++) { network(Sae, h2e); it.tokens = 1 + i; it.token_len = len[i]; ask(); CHECK(it.commits == 2u + i && it.commit_at[1 + i] == it.commit_at[0], "sent again at once, %u times", it.commits); joined8(); }
    network(Sae, h2e); it.tokens = 99; it.token_len = 32; ask(); CHECK(it.commits == 1 + SaeTokens, "%u commits", it.commits); ends(NW_RES_REJECTED, "tokens without an end");
    network(Sae, h2e); it.tokens = 1; it.token_len = 65; ask(); CHECK(it.commits == 1 && C.state == NW_STA_AUTH, "longer than we take: as good as none"); } }
static void wrong_password(void) {
  for (int h2e = 0; h2e < 2; h2e++) for (int kind = 0; kind < 3; kind++) { network(Sae, h2e); it.pass = "another password"; it.honest = kind == 0 ? 15 : kind == 1 ? 1 : 0; const u64 at = g_ms; ask(); CHECK(it.commits == 1 && it.confirms == 1 && !it.assocs && g_ms - at < 20, "at once"); ends(NW_RES_BAD_KEY, "another password");
    it.pass = PASS; ask(); joined8(); }   /* the next one begins with nothing */
  network(Sae, 1); it.pass = "another password"; it.honest = 17; ask(); ends(NW_RES_REJECTED, "it is full, which says nothing of the password"); }
static void silence(void) {
  for (int h2e = 0; h2e < 2; h2e++) {
    network(Sae, h2e); it.quiet = 1; ask(); spin(5000); CHECK(done == -1 && it.commits == 3, "three commits: %u", it.commits); spin(1200); ends(NW_RES_TIMEOUT, "no answer to a commit"); CHECK(it.commits == 3 && it.commit_at[1] - it.commit_at[0] >= 2000, "two seconds for an answer"); it.quiet = 0; ask(); joined8();
    network(Sae, h2e); it.quiet = 2; ask(); spin(5000); CHECK(done == -1 && it.confirms == 3 && it.commits == 1, "three confirms: %u", it.confirms); spin(1200); ends(NW_RES_TIMEOUT, "no answer to a confirm"); it.quiet = 0; ask(); joined8();
    network(Sae, h2e); it.quiet = 2; ask(); spin(3000); CHECK(it.confirms == 2, "%u", it.confirms); it.quiet = 0; spin(1500); CHECK(it.confirms == 3 && it.assocs == 1, "the third one arrives"); joined8();
    network(Sae, h2e); it.quiet = 1; ask(); nw_wifi_join_acked[0]++; spin(500); CHECK(it.commits == 2, "nobody acknowledged it: not two seconds"); it.quiet = 0; nw_wifi_join_acked[0]++; spin(500); joined8();
    network(Sae, h2e); it.refuses = 77; ask(); ends(NW_RES_REJECTED, "refused"); CHECK(it.commits == 1, "once"); } }
static void bad_commits(void) {
  for (int h2e = 0; h2e < 2; h2e++) for (int trick = 1; trick < Tricks; trick++) {
    network(Sae, h2e); it.trick = trick; it.tricks = 1; ask(); CHECK(!it.confirms && C.state == NW_STA_AUTH && done == -1, "trick %d gets no confirm", trick);
    u8 f[24 + 104] = { 0xb0 }; memcpy(f + 24, h2e ? "\3\0\1\0\x7e\0\x13" : "\3\0\1\0\0\0\x13", 8); memcpy(f + 32, it.first, 96); nw_sae_heard_commit(it.room, f, sizeof f); its_commit(); CHECK(it.confirms == 1, "the right one after trick %d counts", trick); joined8();
    network(Sae, h2e); it.trick = trick; it.tricks = 99; ask(); spin(6500); CHECK(!it.confirms, "no confirm"); ends(NW_RES_TIMEOUT, "nothing but tricks"); it.tricks = 0; ask(); joined8(); } }
/* Frames that come when they should not. */
static void order8(void) {
  network(Sae, 1); it.quiet = 1; ask();
  mgmt(IEEE80211_STYPE_AUTH, "\0\0\2\0\0\0", 6); mgmt(IEEE80211_STYPE_AUTH, "\3\0\2\0\0\0", 6); mgmt(IEEE80211_STYPE_AUTH, "\3\0\2\0\x0f\0", 6); mgmt(IEEE80211_STYPE_AUTH, "\3\0\3\0\0\0", 6);
  /* a confirm that would fit when nothing has been worked out yet: made from what the station has itself */
  { u64 made[SaeWords]; u8 c[SaeFrame]; memcpy(made, C.sae.room, sizeof made); const unsigned n = nw_sae_confirm(made, c); mgmt(IEEE80211_STYPE_AUTH, c + 24, n - 24); } CHECK(C.state == NW_STA_AUTH && done == -1 && !it.assocs, "a confirm without a commit, or no SAE at all");
  it.quiet = 0; spin(2100); CHECK(it.assocs == 1, "goes on"); joined8();
  network(Sae, 1); it.quiet = 2; ask(); CHECK(it.confirms == 1, "confirmed"); its_commit(); its_commit(); mgmt(IEEE80211_STYPE_AUTH, "\3\0\1\0\x4c\0\x13\0abcdef", 14); CHECK(it.confirms == 1 && it.commits == 1 && C.state == NW_STA_AUTH, "its commit again changes nothing"); mgmt(IEEE80211_STYPE_AUTH, "\3\0\2\0\0\0\1\0abc", 11); CHECK(done == -1, "short"); it.quiet = 0; spin(2100); joined8();
  /* ended in the clear while there are no keys */
  network(Sae, 1); it.quiet = 1; ask(); mgmt(IEEE80211_STYPE_DEAUTH, "\1\0", 2); ends(NW_RES_REJECTED, "ended by it"); network(Sae, 1); ask(); CHECK(C.state == NW_STA_KEYS, "keys"); mgmt(IEEE80211_STYPE_DEAUTH, "\x0f\0", 2); ends(NW_RES_REJECTED, "ended by it");
  network(Sae, 1); ask(); CHECK(C.state == NW_STA_KEYS, "keys"); mgmt(IEEE80211_STYPE_ACTION, "\x08\0\1\2", 4); mgmt(IEEE80211_STYPE_ACTION, "\3\0\1\2\x10\0\0\0\0", 9); CHECK(!robust.count, "no action frames before the keys"); spin(8200); ends(NW_RES_TIMEOUT, "no message 3"); CHECK(robust.count == 1 && robust.plain == 1, "a goodbye without keys"); }
/* A network that offers both is joined with WPA2, and what we say is what was said before there was SAE, byte for byte. */
static void mixed(void) {
  static const u8 was[] = { 0x31, 4, 10, 0, 0, 7, 'm', 'a', 'd', 'e', '-', 'u', 'p', 1, 8, 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24, 50, 4, 0x30, 0x48, 0x60, 0x6c, 48, 20, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 2, 0, 0 };
  for (int kind = Mixed; kind <= Wpa2; kind++) for (int h2e = 0; h2e < 2; h2e++) for (int raw = 0; raw < 2; raw++) { network(kind, h2e); done = -1;
    if (raw) nw_wifi_connect_pmk((const u8 *)SSID, strlen(SSID), 0, ap.pmk); else nw_wifi_connect((const u8 *)SSID, strlen(SSID), 0, PASS, strlen(PASS)); spin(5);
    CHECK(C.state == NW_STA_KEYS && !C.sae.on && !C.sae.h2e && !C.sta->mfp, "WPA2"); CHECK(it.said_len == sizeof was && !memcmp(it.said, was, sizeof was), "the request, %u bytes", it.said_len);
    CHECK(sent.info == 0x10a && sent.dlen == 22 && !memcmp(sent.frame + 99, RSN, 22), "message 2: %x", sent.info); memcpy(ap.snonce, sent.frame + 17, 32); derive(ap.anonce, ap.snonce, ap.next); CHECK(mic_ok(ap.next), "its MIC");
    u8 f[600], kd[120] = { 0 }; unsigned n = rsn_of_it(kd); n += gtk_kde(kd + n, 1, ap.gtk[1]); if (h2e) { memcpy(kd + n, more_of_it(), 3); n += 3; } eapol_in(f, frame(f, 0x13ca, ++ap.rc, ap.anonce, 0, ap.next, kd, pad(kd, n)), 0); CHECK(sent.info == 0x30a && mic_ok(ap.next), "message 4"); memcpy(ap.ptk, ap.next, 48); spin(20); CHECK(done == NW_RES_OK && C.state == NW_STA_UP, "joined");
    mgmt(IEEE80211_STYPE_ACTION, "\x08\0\1\2", 4); CHECK(!robust.count, "no protected questions here"); sent.info = 0; group_msg(2, ++ap.rc, 7); CHECK(sent.info == 0x302 && holds(2, ap.gtk[2]), "a new group key"); mgmt(IEEE80211_STYPE_DEAUTH, "\3\0", 2); CHECK(lost == 1 && !robust.count, "a goodbye in the clear counts, there is no other"); }
  /* two of the same name: the one with the pre-shared key, however weak; and of two with SAE the stronger */
  network(Sae, 1); static const u8 Other[6] = { 0x02, 9, 9, 9, 9, 9 }; HERE = Other; it.kind = Wpa2; beacon(); CHECK(g_nbss == 2, "both"); g_bss[1].signal = -88; nw_wifi_connect((const u8 *)SSID, strlen(SSID), 0, PASS, strlen(PASS)); spin(1); CHECK(!memcmp(C.ap.bssid, Other, 6) && !C.sae.on, "the one with WPA2");
  for (int k = 0; k < 2; k++) { network(Sae, 1); HERE = Other; beacon(); g_bss[k].signal = -88; it.quiet = 1; HERE = k ? AP : Other; nw_wifi_connect((const u8 *)SSID, strlen(SSID), 0, PASS, strlen(PASS)); spin(1); CHECK(!memcmp(C.ap.bssid, HERE, 6) && C.sae.on, "the stronger one"); } }
static void refused8(void) {
  network(Sae, 1); nw_wifi_connect_pmk((const u8 *)SSID, strlen(SSID), 0, ap.pmk); spin(5); CHECK(!it.commits && !sent.info, "a derived key is of no use"); ends(NW_RES_UNSUPPORTED, "a derived key"); nw_wifi_connect_open((const u8 *)SSID, strlen(SSID), 0); spin(5); ends(NW_RES_NOT_FOUND, "never open"); CHECK(!it.commits, "nothing sent");
  u8 e[64]; memcpy(e, RsnSae, 28); CHECK(!sae_check(e) && rsn_check(e), "ours"); CHECK(sae_check(RsnMixed) && !rsn_check(RsnMixed) && sae_check(0) && sae_check(RSN), "not ours");
  static const struct { u8 at, is; const char *what; } c[] = { { 2, 2, "version" }, { 7, 2, "group in TKIP" }, { 13, 9, "GCMP for ours" }, { 19, 2, "WPA2" }, { 19, 6, "WPA2, SHA-256" }, { 19, 9, "only FT" }, { 19, 24, "only the newer SAE" }, { 20, 0x0c, "without protected frames" }, { 27, 11, "GMAC for goodbyes" }, { 22, 1, "a list that is not there" }, { 8, 9, "too many ciphers" }, { 14, 200, "too many kinds" }, { 1, 4, "short" } };
  for (unsigned i = 0; i < ARRAY_SIZE(c); i++) { memcpy(e, RsnSae, 28); e[c[i].at] = c[i].is; CHECK(sae_check(e), "%s", c[i].what); } memcpy(e, RsnSae, 28); e[20] = 0x80; CHECK(!sae_check(e), "protected frames when we want them"); e[1] = 20; CHECK(!sae_check(e), "nothing said of the last cipher");
  { static const u8 more[] = { 48, 50, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4, 3, 0, 0, 0x0f, 0xac, 24, 0, 0x0f, 0xac, 8, 0, 0x0f, 0xac, 9, 0xcc, 0, 1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 0, 0x0f, 0xac, 6 }; CHECK(!sae_check(more), "with kinds we do not know"); }
  for (int i = 0; i < 200000; i++) { u8 *x = malloc(2 + 40); memcpy(x, RsnSae, 28); arc4random_buf(x + 28, 14); x[1] = arc4random_uniform(41); for (int k = arc4random_uniform(4); k--;) x[2 + arc4random_uniform(40)] = arc4random(); u8 *exact = malloc(2 + x[1]); memcpy(exact, x, 2 + x[1]); sae_check(exact); free(exact); free(x); } }
static void goodbyes8(void) {
  const u32 good = RX_FLAG_DECRYPTED;
  link8(1); mgmt(IEEE80211_STYPE_DEAUTH, "\3\0", 2); mgmt(IEEE80211_STYPE_DISASSOC, "\x08\0", 2); its(IEEE80211_STYPE_DEAUTH, "\3\0", 2, 9, 0); its(IEEE80211_STYPE_DEAUTH, "\3\0", 2, 0, good); its(IEEE80211_STYPE_DEAUTH, "", 0, 8, good); spin(300); CHECK(!lost && C.state == NW_STA_UP && !robust.count, "in the clear, not decrypted, without a number, cut off");
  its(IEEE80211_STYPE_ACTION, "\x05\0\0", 3, 20, good); its(IEEE80211_STYPE_DEAUTH, "\3\0", 2, 20, good); its(IEEE80211_STYPE_DEAUTH, "\3\0", 2, 19, good); CHECK(!lost, "an old number"); its(IEEE80211_STYPE_DEAUTH, "\3\0", 2, 21, good); CHECK(lost == 1 && C.state == NW_STA_IDLE && !robust.count, "protected: the end, and no answer"); link8(0); its(IEEE80211_STYPE_DISASSOC, "\x08\0", 2, 1, good); CHECK(lost == 1, "the numbers begin again with a new link");
  link8(1); const u8 *k = it.igtk[0]; to_all(IEEE80211_STYPE_DEAUTH, 4, 21, k, 1); to_all(IEEE80211_STYPE_DEAUTH, 4, 21, k, 2); to_all(IEEE80211_STYPE_DEAUTH, 4, 21, k, 3); to_all(IEEE80211_STYPE_DEAUTH, 5, 21, k, 0); to_all(IEEE80211_STYPE_DEAUTH, 6, 21, k, 0); to_all(IEEE80211_STYPE_DEAUTH, 1, 21, k, 0); to_all(IEEE80211_STYPE_DEAUTH, 4 + 256, 21, k, 0); to_all(IEEE80211_STYPE_DEAUTH, 4, 20, k, 0); to_all(IEEE80211_STYPE_DEAUTH, 4, 21, it.igtk[1], 0); to_all(IEEE80211_STYPE_ACTION, 4, 22, k, 0);
  CHECK(!lost && C.state == NW_STA_UP, "to all: a wrong check, frame, key or number"); to_all(IEEE80211_STYPE_DISASSOC, 4, 21, k, 0); CHECK(lost == 1, "to all, and right"); network(Sae, 1); ask(); to_all(IEEE80211_STYPE_DEAUTH, 4, 21, k, 0); CHECK(C.state == NW_STA_KEYS, "to all, before there are keys"); }
static void questions(void) {
  const u32 good = RX_FLAG_DECRYPTED; link8(1); mgmt(IEEE80211_STYPE_ACTION, "\x08\0\1\2", 4); its(IEEE80211_STYPE_ACTION, "\x08\0\1", 3, 1, good); CHECK(!robust.count, "asked in the clear, or half"); its(IEEE80211_STYPE_ACTION, "\x08\0\x34\x12", 4, 2, good); CHECK(robust.count == 1 && robust.n == 4 && !memcmp(robust.body, "\x08\1\x34\x12", 4) && robust.fc == IEEE80211_STYPE_ACTION, "asked and answered");
  /* aggregates are agreed on under protection too */
  C.sta->deflink.ht_cap.ht_supported = true; mgmt(IEEE80211_STYPE_ACTION, "\3\0\7\2\x10\0\0\0\0", 9); CHECK(robust.count == 1, "in the clear"); its(IEEE80211_STYPE_ACTION, "\3\0\7\2\x10\0\0\0\0", 9, 3, good); CHECK(robust.count == 2 && robust.n == 9 && !memcmp(robust.body, "\3\1\7\0\0", 5), "agreed"); spin(50); nw_wifi_ba_again(); CHECK(robust.count == 3 && robust.n == 6 && robust.body[1] == 2, "and ended"); C.sta->deflink.ht_cap.ht_supported = false;
  /* a goodbye in the clear that may be true */
  mgmt(IEEE80211_STYPE_DEAUTH, "\7\0", 2); CHECK(robust.count == 4 && robust.n == 4 && !memcmp(robust.body, "\x08\0", 2), "we ask"); u8 a[4] = { 8, 1, robust.body[2], robust.body[3] }; mgmt(IEEE80211_STYPE_DISASSOC, "\7\0", 2); CHECK(robust.count == 4, "once"); mgmt(IEEE80211_STYPE_ACTION, a, 4); a[2] ^= 0x80; its(IEEE80211_STYPE_ACTION, a, 4, 4, good); a[2] ^= 0x80; spin(320); CHECK(robust.count >= 5, "again"); its(IEEE80211_STYPE_ACTION, a, 4, 5, good); { unsigned n = robust.count; spin(2000); CHECK(!lost && robust.count == n, "it knows us"); mgmt(IEEE80211_STYPE_DEAUTH, "\6\0", 2); CHECK(robust.count == n, "not again for a while"); spin(8500); mgmt(IEEE80211_STYPE_DEAUTH, "\6\0", 2); CHECK(robust.count == n + 1, "but then"); spin(700); CHECK(!lost, "time for an answer"); spin(500); CHECK(lost == 1 && C.state == NW_STA_IDLE, "it does not"); CHECK(robust.fc == IEEE80211_STYPE_ACTION, "and nobody to say goodbye to"); } }
static void renewals(void) {
  const u32 good = RX_FLAG_DECRYPTED; link8(1); u8 old[16]; memcpy(old, it.igtk[0], 16);
  sent.info = 0; group8(2, 5, 3); CHECK(sent.info == 0x300 && mic8(ap.ptk) && holds(2, ap.gtk[2]) && !lost, "a new group key: %x", sent.info); to_all(IEEE80211_STYPE_DEAUTH, 5, 3, it.igtk[1], 0); CHECK(!lost, "its number has been");
  group8(2, 5, 0); CHECK(sent.info == 0x300 && slot[2].sets == 1, "again: answered, nothing installed"); to_all(IEEE80211_STYPE_DEAUTH, 5, 2, it.igtk[1], 0); CHECK(!lost, "and the old numbers stay old"); to_all(IEEE80211_STYPE_DEAUTH, 5, 4, it.igtk[1], 0); CHECK(lost == 1, "the new key ends it");
  link8(1); arc4random_buf(it.igtk[0], 16); memcpy(old, C.igtk[0].key, 16); new_gtk(1); group8(1, 4, 0); to_all(IEEE80211_STYPE_DEAUTH, 4, 99, old, 0); CHECK(!lost && sent.info == 0x300, "the key before"); to_all(IEEE80211_STYPE_DEAUTH, 4, 1, it.igtk[0], 0); CHECK(lost == 1, "the one in its place");
  link8(0); new_gtk(2); group8(2, 0, 0); CHECK(sent.info == 0x300 && !lost, "without a key for goodbyes"); { u8 f[600], kd[80] = { 0 }; new_gtk(3); unsigned n = gtk_kde(kd, 3, ap.gtk[3]); sent.info = 0; eapol_in(f, frame(f, 0x1382, ++ap.rc, 0, 7, ap.ptk, kd, n), 1); eapol_in(f, frame(f, 0x1380, ++ap.rc, 0, 7, ap.ptk, kd, n), 1); eapol_in(f, frame8(f, 0x1382, ++ap.rc, 0, 7, ap.ptk, kd, n), 1); CHECK(!sent.info && !slot[3].sets, "signed as WPA2 does it"); }
  nw_wifi_rekey_test = 2; spin(2); CHECK(sent.info == 0xb00 && mic8(ap.ptk), "we ask for one: %x", sent.info); }
static void pair_renewal(void) {
  const u32 good = RX_FLAG_DECRYPTED; network(Sae, 1); nw_wifi_rekey = 3; ask(); joined8(); its(IEEE80211_STYPE_ACTION, "\x08\0\1\2", 4, 5000, good); CHECK(robust.count == 1 && robust.pn == 1, "answered");
  arc4random_buf(ap.anonce, 32); first8(0x88, 1); CHECK(sent.info == 0x308 && sent.dlen == 31, "message 2 on a live link: %x", sent.info); memcpy(ap.snonce, sent.frame + 17, 32); nw_sae_ptk(it.pmk, HERE, STA, ap.anonce, ap.snonce, ap.next); CHECK(mic8(ap.next), "its MIC");
  auto_ack = 0; third8(1, 4, 20, 1); CHECK(sent.info == 0x308 && !sent.dlen && mic8(ap.next) && slot[0].sets == 1, "message 4, the old key still in"); auto_ack = 1; spin(5); CHECK(slot[0].sets == 2 && !memcmp(slot[0].key, ap.next + 32, 16) && !lost, "the new key"); memcpy(ap.ptk, ap.next, 48);
  robust.pn = 0; its(IEEE80211_STYPE_ACTION, "\x08\0\3\4", 4, 1, good); CHECK(robust.count == 2 && robust.body[2] == 3, "the numbers begin again, on both sides"); to_all(IEEE80211_STYPE_DEAUTH, 4, 20, it.igtk[0], 0); CHECK(!lost, "the other key's do not"); }
static void third_messages(void) {
  static const struct { int h2e; typeof(spoil) s; const char *what; } c[] = { { 1, { .no_more = 1 }, "its second element is missing" }, { 1, { .no_more = 1, .other_more = 1 }, "another second element" }, { 0, { .other_more = 1 }, "one that the beacons did not have" }, { 1, { .other_more = 1 }, "two of them" },
    { 1, { .igtk_len = 27 }, "a short key for goodbyes" }, { 1, { .igtk_len = 30 }, "a long one" }, { 1, { .igtk_id = 3 }, "one with another key's number" }, { 1, { .igtk_id = 6 }, "or with a beacon key's" }, { 1, { .igtk_id = 260 }, "or a big one" }, { 1, { .two = 1 }, "two of those" } };
  for (unsigned i = 0; i < ARRAY_SIZE(c); i++) { network(Sae, c[i].h2e); ask(); second8(); spoil = c[i].s; sent.info = 0; third8(1, 4, 20, 0); CHECK(!sent.info && C.state == NW_STA_KEYS, "%s", c[i].what); memset(&spoil, 0, sizeof spoil); third8(1, 4, 20, 0); CHECK(sent.info == 0x308, "the right one"); spin(20); CHECK(done == NW_RES_OK, "joined"); }
  /* message 3 twice: the key for goodbyes keeps its count */
  network(Sae, 1); auto_ack = 0; ask(); second8(); third8(1, 4, 20, 0); third8(1, 4, 0, 0); CHECK(sent.info == 0x308, "answered again"); memcpy(ap.ptk, ap.next, 48); auto_ack = 1; spin(20); CHECK(done == NW_RES_OK, "joined"); to_all(IEEE80211_STYPE_DEAUTH, 4, 20, it.igtk[0], 0); CHECK(!lost, "an old goodbye"); }
static void comebacks(void) {
  network(Sae, 1); it.comeback = 2; it.comeback_tu = 1000; ask(); CHECK(it.assocs == 1 && done == -1, "asked to come again"); spin(900); CHECK(it.assocs == 1, "not yet"); spin(300); CHECK(it.assocs == 2 && it.commits == 1, "the association alone"); spin(1200); CHECK(it.assocs == 3, "and once more"); joined8();
  network(Sae, 1); it.comeback = 3; it.comeback_tu = 1000; ask(); spin(2500); CHECK(it.assocs == 3, "%u", it.assocs); ends(NW_RES_REJECTED, "for ever");
  static const u32 long_[] = { 5000, 0x80000000u, 0xffffffffu }; for (int i = 0; i < 3; i++) { network(Sae, 1); it.comeback = 1; it.comeback_tu = long_[i]; ask(); ends(NW_RES_REJECTED, "too long"); } }
static void noise8(void) {   /* anything in any step, at the edge of what was received */
  for (int i = 0; i < 30000; i++) { if (i % 300 == 0) { network(Sae, i / 300 & 1); it.quiet = i / 300 % 4; ask(); if (C.state == NW_STA_KEYS && i / 600 & 1) { second8(); third8(1, 4, 20, 0); spin(20); } }
    u8 b[140]; arc4random_buf(b, sizeof b); unsigned n = arc4random_uniform(140); const u16 kind[] = { IEEE80211_STYPE_AUTH, IEEE80211_STYPE_AUTH, IEEE80211_STYPE_ASSOC_RESP, IEEE80211_STYPE_ACTION }; const u16 st = kind[i & 3];
    if (st == IEEE80211_STYPE_AUTH) memcpy(b, "\3\0", 2), b[2] = 1 + (i >> 2 & 1), b[3] = 0, b[4] = "\0\x4c\x7e\0"[i >> 3 & 3], b[5] = 0, b[6] = 19, b[7] = 0; else if (st == IEEE80211_STYPE_ACTION) b[0] = i & 4 ? 8 : 3, b[1] = 0;
    if (C.state < NW_STA_AUTH) continue; struct sk_buff *skb = alloc_skb(24 + n, 0); struct ieee80211_mgmt *m = skb_put_zero(skb, 24); m->frame_control = cpu_to_le16(IEEE80211_FTYPE_MGMT | st | (i & 16 ? IEEE80211_FCTL_PROTECTED : 0)); memcpy(m->da, i & 32 ? STA : (const u8 *)"\xff\xff\xff\xff\xff\xff", 6); memcpy(m->sa, AP, 6); memcpy(m->bssid, AP, 6); skb_put_data(skb, b, n);
    memset(&robust, 0, sizeof robust); robust.pn = C.robust_sent; rx(skb, i & 16 ? RX_FLAG_DECRYPTED : 0); CHECK(it.assocs <= 1 || C.state != NW_STA_UP || slot[0].on, "alive"); } }
static void words8(void) { CHECK(strstr(lines, "hashed point") && strstr(lines, "searched point") && strstr(lines, "another password"), "said"); CHECK(!strstr(lines, SSID) && !strstr(lines, PASS) && !strcasestr(lines, "1122334455"), "and nothing private"); }

int main(void) {
  lx_plat = &plat; lx_root_init(); setvbuf(stdout, 0, _IOLBF, 0); HERE = AP;
  static struct ieee80211_supported_band two, five; static struct ieee80211_channel c2[11], c5; static struct ieee80211_rate rates_all[12]; static const int br[12] = { 10, 20, 55, 110, 60, 90, 120, 180, 240, 360, 480, 540 };
  for (int i = 0; i < 12; i++) rates_all[i].bitrate = br[i]; for (int i = 0; i < 11; i++) c2[i].center_freq = 2412 + 5 * i; c5.center_freq = 5765; c5.band = NL80211_BAND_5GHZ;
  two.channels = c2; two.n_channels = 11; two.bitrates = rates_all; two.n_bitrates = 12; five.channels = &c5; five.n_channels = 1; five.bitrates = rates_all + 4; five.n_bitrates = 8;
  struct ieee80211_hw *hw = ieee80211_alloc_hw_nm(64, &ops, "t"); hw->wiphy->bands[NL80211_BAND_2GHZ] = &two; hw->wiphy->bands[NL80211_BAND_5GHZ] = &five; hw->sta_data_size = 64; hw->vif_data_size = 64; hw->chanctx_data_size = 16;
  memcpy(hw->wiphy->perm_addr, STA, 6); struct nw_wifi_events ev = { ev_scan, ev_conn, ev_lost, ev_rx }; nw_wifi_set_events(&ev);
  nw_pbkdf2_sha1(PASS, strlen(PASS), (const u8 *)SSID, strlen(SSID), 4096, ap.pmk, 32); nw_sta_ready(hw); spin(5); nw_sta_scan_done(false);
#define RUN(t) do { int c = checks; t(); printf("PASS %-15s %d checks\n", #t, checks - c); } while (0)
  RUN(vectors); RUN(joins8); RUN(tokens); RUN(wrong_password); RUN(silence); RUN(bad_commits); RUN(order8); RUN(mixed); RUN(refused8); RUN(goodbyes8); RUN(questions); RUN(renewals); RUN(pair_renewal); RUN(third_messages); RUN(comebacks); RUN(noise8); RUN(words8); return 0; }
