// SPDX-License-Identifier: BSD-2-Clause-Patent
/* Joins and leaves: the station of the driver, as built, against the made-up access point of the key renewal test (harness, see station.py)
 * and a model of what ath11k and the radio keep over a join. Made-up keys and addresses only. */
static unsigned g_freq = 2437; static int plain;   /* the access point: 0 WPA2, 1 no password, 2 WEP, 3 says no password and has WPA2 */
struct sk_buff; struct ieee80211_hw; struct ieee80211_vif; struct ieee80211_sta; struct ieee80211_bss_conf; struct ieee80211_hdr;
static unsigned extra(unsigned char *), answer(unsigned char *); static int silent(struct ieee80211_hdr *, struct sk_buff *);
static int op_sta(struct ieee80211_hw *, struct ieee80211_vif *, struct ieee80211_sta *, int, int);
static void op_info(struct ieee80211_hw *, struct ieee80211_vif *, struct ieee80211_bss_conf *, unsigned long long);
static void op_cfg(struct ieee80211_hw *, struct ieee80211_vif *, unsigned long long);
static void op_flush(struct ieee80211_hw *, struct ieee80211_vif *, unsigned, bool);
struct ieee80211_tx_queue_params; static int op_rules(struct ieee80211_hw *, struct ieee80211_vif *, unsigned, unsigned short, const struct ieee80211_tx_queue_params *); static int more;   /* abilities it names besides */
static void heard_line(const char *);
#ifndef JOIN_INC
#define JOIN_INC "join.inc"
#endif
#include JOIN_INC

/* ---- the model: a trace of the calls, and the rate that ath11k keeps ---- */
static char trace[2000]; static int answers = 1, dead, auths; static unsigned kept_rate, used_rate, vdev_up, started, waiting; static u8 last_to[6];
enum { None, Cck1 = 0x43, Ofdm6 = 0x3 };
static void t(const char *w) { strlcat(trace, w, sizeof trace); strlcat(trace, " ", sizeof trace); }
unsigned nw_wifi_mgmt_rate(void) { return kept_rate; }
void nw_wifi_stale_rate(int five) { kept_rate = five ? Cck1 : Ofdm6; }
static int op_sta(struct ieee80211_hw *hw, struct ieee80211_vif *v, struct ieee80211_sta *s, int from, int to) {
  char w[8]; snprintf(w, sizeof w, "%d>%d", from, to); t(w);
  if (from == 0 && to == 1) { CHECK(!started && !vdev_up, "started twice"); started = 1; used_rate = kept_rate; }   /* ath11k_mac_start_vdev_delay */
  if (from == 1 && to == 0) { CHECK(started, "stopped, not started"); started = 0; }
  return 0; }
static struct { int warn, quick, slot; char q[4][32]; } radio; static u64 told; static int calls, color, calls_mu;   /* what the radio goes by */
static void op_info(struct ieee80211_hw *hw, struct ieee80211_vif *v, struct ieee80211_bss_conf *b, unsigned long long c) {
  if (c & BSS_CHANGED_BASIC_RATES) {   /* ath11k_recalculate_mgmt_rate: needs the channel, takes the lowest */
    CHECK(b->chanctx_conf && b->basic_rates && b->beacon_int == 100, "channel, rates and interval are there"); t(started ? "rates*" : "rates");
    kept_rate = b->chanctx_conf->def.chan->band == NL80211_BAND_5GHZ ? Ofdm6 : (b->basic_rates & 15) ? Cck1 : Ofdm6; if (started) used_rate = kept_rate; }
  else t("info");
  told |= c; if (c & BSS_CHANGED_HE_BSS_COLOR) { color = b->he_bss_color.color; CHECK(b->he_support && v->cfg.assoc && !vdev_up, "in the order of Linux"); } if (c & BSS_CHANGED_ERP_CTS_PROT) radio.warn = b->use_cts_prot; if (c & BSS_CHANGED_ERP_PREAMBLE) radio.quick = b->use_short_preamble; if (c & BSS_CHANGED_ERP_SLOT) radio.slot = b->use_short_slot; }
static int op_rules(struct ieee80211_hw *hw, struct ieee80211_vif *v, unsigned link, unsigned short ac, const struct ieee80211_tx_queue_params *p) {
  CHECK(!link && ac < 4 && p->aifs >= 2 && !p->uapsd, "rules for a kind"); calls++; calls_mu += p->mu_edca; static const int no[] = { 3, 2, 0, 1 }; if (p->mu_edca) CHECK(p->mu_edca_param_rec.mu_edca_timer == 8 && p->mu_edca_param_rec.aifsn >> 5 == no[ac], "for its kind"); snprintf(radio.q[ac], 32, "%d/%d/%d/%d", p->aifs, p->cw_min, p->cw_max, p->txop); return 0; }
static void op_cfg(struct ieee80211_hw *hw, struct ieee80211_vif *v, unsigned long long c) { if (!(c & BSS_CHANGED_ASSOC)) return; t(v->cfg.assoc ? "up" : "down"); CHECK(vdev_up != v->cfg.assoc, "up or down twice"); vdev_up = v->cfg.assoc; }
static void op_flush(struct ieee80211_hw *hw, struct ieee80211_vif *v, unsigned q, bool drop) { CHECK(!drop, "flush"); t("flush"); waiting = 0; }
void key_call(int what) { if (what) t(what == 1 ? "key" : "nokey"); }
/* What the radio does with a frame. A 5 GHz radio has no CCK: this is where we think the firmware stops. */
static int data_out, data_clear, said_ht, said_wmm, said_caps, number; static u8 said_he[64];   /* the element */
static int silent(struct ieee80211_hdr *h, struct sk_buff *skb) {
  if (skb->mark == 1) { data_out++; number = skb->priority; data_clear += !IEEE80211_SKB_CB(skb)->control.hw_key; return 1; }
  if (!ieee80211_is_mgmt(h->frame_control) || ieee80211_is_action(h->frame_control)) return 0;
  CHECK(started && skb->mark == 5, "a running interface"); memcpy(last_to, h->addr1, 6); waiting++;
  if (used_rate == Cck1 && C.ap.freq >= 4900) dead = 1;
  if (ieee80211_is_deauth(h->frame_control)) { CHECK(skb->len == 26 && skb->data[24] == 3 && !skb->data[25] && !memcmp(h->addr3, AP, 6), "goodbye"); t("bye"); return 1; }
  if (ieee80211_is_auth(h->frame_control)) { auths++; if (auths == 1) t("auth"); }
  if (!answers || memcmp(h->addr1, AP, 6)) return 1;
  if (ieee80211_is_assoc_req(h->frame_control)) { t("assoc"); const u8 *e = cfg80211_find_ie(WLAN_EID_HT_CAPABILITY, skb->data + 28, skb->len - 28); said_ht = e ? e[2] | e[3] << 8 : -1;
    e = cfg80211_find_ext_ie(WLAN_EID_EXT_HE_CAPABILITY, skb->data + 28, skb->len - 28); memset(said_he, 0, sizeof said_he); if (e) memcpy(said_he, e, e[1] + 2);
    said_caps = skb->data[24] | skb->data[25] << 8; const struct element *w = cfg80211_find_vendor_elem(0x50f2, 2, skb->data + 28, skb->len - 28); said_wmm = w && w->datalen == 7 && !w->data[4] && w->data[5] == 1; } return 0; }
static char lines[4 << 20]; static void heard_line(const char *s) { strlcat(lines, s, sizeof lines); strlcat(lines, "\n", sizeof lines); }

/* ---- beacons ---- */
static struct { int ds, ht, dslen, htlen; } say = { -1, -1, 1, 22 };
/* What makes a network one of Wi-Fi 6: the abilities of n and ac, its own, its rules, the ones for many at once, and the width (80 MHz on 153). */
static struct { unsigned on; int refuses; unsigned char e[7][64]; } six = { 0, 0, { { 45, 26, 0xef, 9, 0x17, 255, 255 }, { 191, 12, 0xb2, 0x59, 0x82, 0x33, 0xfa, 255 },
  { 255, 28, 35, 5, 0, 0, 0x18, 0, 0, 0x44, 0x20, 2, 0xc0, 0x0f, 0, 0x80, 0, 0, 0, 0, 0xfa, 0xff, 0xfa, 0xff, 0x39, 0x1c, 0xc7, 0x71, 0x1c, 7 }, { 255, 7, 36, 0x14, 0x34, 0, 0x29, 0xfc, 0xff },
  { 255, 14, 38, 3, 0, 0xa4, 8, 0x21, 0xa4, 8, 0x42, 0x43, 8, 0x62, 0x32, 8 }, { 192, 5, 1, 155, 0, 0, 0 }, { 61, 22, 153, 5 } } };
static unsigned answer(unsigned char *b) { memcpy(b, "\x11\x04\0\0\x01\xc0", 6); if (!(six.on & 4) || six.refuses) return 6; memcpy(b + 6, six.e[2], six.e[2][1] + 2); return 8 + six.e[2][1]; }
static unsigned char wmm[26] = { 221, 24, 0, 0x50, 0xf2, 2, 1, 1 }; static int says_wmm, erp = -1;
static unsigned extra(unsigned char *b) { unsigned n = 0; if (says_wmm) { memcpy(b + n, wmm, 26); n += 26; } for (int i = 0; i < 7; i++) if (six.on >> i & 1) { memcpy(b + n, six.e[i], six.e[i][1] + 2); n += six.e[i][1] + 2; } if (erp >= 0) { b[n++] = 42; b[n++] = 1; b[n++] = erp; } if (say.ds >= 0) { b[n++] = 3; b[n++] = say.dslen; for (int i = 0; i < say.dslen; i++) b[n++] = say.ds; } if (say.ht >= 0) { b[n++] = 61; b[n++] = say.htlen; memset(b + n, 0, say.htlen); if (say.htlen) b[n] = say.ht; n += say.htlen; } return n; }
static void hear(unsigned mhz, int ds, int ht) { g_freq = mhz; say.ds = ds; say.ht = ht; beacon(); }
static void leave(void) { nw_wifi_disconnect(); spin(5); g_nbss = 0; trace[0] = 0; auths = 0; dead = 0; answers = 1; lost = 0; done = -1; }
static void start(void) { ap.idx = 1; auto_ack = 1; m4_pending = 0; new_gtk(1); nw_wifi_connect_pmk((const u8 *)SSID, strlen(SSID), 0, ap.pmk); spin(5); }
static void whole(unsigned mhz) {   /* one full join there */
  leave(); hear(mhz, -1, -1); CHECK(g_nbss == 1, "one network"); start(); CHECK(sent.info == 0x10a, "message 2"); memcpy(ap.snonce, sent.frame + 17, 32); derive(ap.anonce, ap.snonce, ap.next); msg3(1, 0, 0); spin(20); memcpy(ap.ptk, ap.next, 48);
  CHECK(done == NW_RES_OK && C.state == NW_STA_UP && vdev_up && started, "joined"); }
#define IS(want) CHECK(!strcmp(trace, want), "\n  %s\nnot\n  %s", trace, want)

static void order(void) {
  nw_wifi_fix = 127; whole(5765); IS("rates 0>1 info auth 1>2 assoc 2>3 rates* up key 3>4 "); CHECK(nw_wifi_join_acked[0] + nw_wifi_join_acked[1] >= 0, "counts");
  trace[0] = 0; nw_wifi_disconnect(); spin(5); IS("bye flush nokey nokey 4>3 3>2 2>1 1>0 down "); CHECK(!started && !vdev_up && !lost, "all undone");
  nw_wifi_fix = 0; whole(5765); IS("0>1 info auth 1>2 assoc 2>3 rates* up key 3>4 "); trace[0] = 0; nw_wifi_disconnect(); spin(5); IS("nokey nokey down 4>3 3>2 2>1 1>0 ");
  nw_wifi_fix = 8; whole(5765); trace[0] = 0; nw_wifi_disconnect(); spin(5); IS("nokey nokey 4>3 3>2 2>1 1>0 down "); nw_wifi_fix = 16; whole(5765); trace[0] = 0; nw_wifi_disconnect(); spin(5); IS("bye flush nokey nokey down 4>3 3>2 2>1 1>0 ");
  /* the way is the same however the switch stands at the end */
  for (int a = 0; a < 128; a += 3) for (int b = 0; b < 128; b += 17) { nw_wifi_fix = a; whole(a & 1 ? 5765 : 2437); nw_wifi_fix = b; nw_wifi_disconnect(); spin(5); CHECK(!started && !vdev_up && !C.sta && !C.ctx, "%d %d", a, b); }
  nw_wifi_fix = 127; }
static void who_leaves(void) {
  nw_wifi_fix = 127; whole(2437); trace[0] = 0; u8 r[2] = { 3, 0 }; mgmt(IEEE80211_STYPE_DEAUTH, r, 2); CHECK(lost == 1, "ended by the access point"); IS("nokey nokey 4>3 3>2 2>1 1>0 down ");
  whole(2437); trace[0] = 0; { u64 at = g_ms; while (!lost && g_ms - at < 9000) { nw_wifi_data_unacked++; nw_sta_run(); lx_pump(); g_ms += 10; } } CHECK(lost == 1, "silent"); IS("nokey nokey 4>3 3>2 2>1 1>0 down ");
  whole(2437); trace[0] = 0; leave(); whole(2437); CHECK(C.gone == 0, "a new link knows nothing of it"); trace[0] = 0; nw_wifi_disconnect(); spin(5); CHECK(strstr(trace, "bye"), "said");
  /* ended while the keys are awaited, and given up by us */
  leave(); hear(2437, -1, -1); start(); CHECK(C.state == NW_STA_KEYS, "keys"); trace[0] = 0; u8 f[2] = { 15, 0 }; mgmt(IEEE80211_STYPE_DEAUTH, f, 2); IS("3>2 2>1 1>0 down "); CHECK(done == NW_RES_REJECTED, "result");
  leave(); hear(2437, -1, -1); start(); trace[0] = 0; spin(8200); CHECK(done == NW_RES_TIMEOUT, "result"); IS("bye flush 3>2 2>1 1>0 down ");
  leave(); hear(2437, -1, -1); answers = 0; start(); spin(4000); CHECK(done == NW_RES_TIMEOUT && auths == 8, "%d tries", auths); IS("rates 0>1 info auth 1>0 "); }
/* The reason we think the firmware stops, and that the change removes it. */
static void rates(void) {
  for (int fixed = 0; fixed < 2; fixed++) for (int from = 0; from < 2; from++) for (int to = 0; to < 2; to++) {
    leave(); nw_wifi_fix = fixed ? 2 : 0; kept_rate = 0; whole(from ? 5765 : 2437); whole(to ? 5765 : 2437); CHECK(dead == (!fixed && !from && to), "fix %d from %d to %d: %d", fixed, from, to, dead);
    CHECK(used_rate == (to ? Ofdm6 : Cck1), "after the association it is right either way"); }
  leave(); kept_rate = 0; nw_wifi_fix = 0; whole(5765); CHECK(!dead, "the first join of a start has no old rate"); }
static void ghosts(void) {
  for (int kind = 1; kind < 3; kind++) for (int fix = 0; fix < 32; fix += 31) for (int five = 0; five < 2; five++) {
    leave(); nw_wifi_fix = fix; kept_rate = 0; whole(five ? 5765 : 2437); leave(); hear(five ? 5765 : 2437, -1, -1); nw_wifi_ghost = kind; start(); CHECK(auths == 1 && !nw_wifi_ghost && memcmp(last_to, AP, 6) && last_to[0] == 2 && C.state == NW_STA_AUTH, "to nobody, once");
    CHECK(dead == (kind == 2 && !fix && five), "kind %d fix %d five %d", kind, fix, five); spin(4000); CHECK(done == NW_RES_TIMEOUT && auths == 8 && !started, "ends as with an access point that is gone");
    whole(five ? 5765 : 2437); CHECK(!memcmp(last_to, AP, 6), "the next one is real"); }
  nw_wifi_fix = 127; }
static u32 at(unsigned mhz, int ds, int ht) { leave(); hear(mhz, ds, ht); return g_nbss ? g_bss[0].freq : 0; }
static void channels(void) {
  nw_wifi_fix = 127; for (int own = 1; own < 14; own++) for (int off = -3; off < 4; off++) { int h = own + off; if (h < 1 || h > 13) continue; int want = own > 11 ? (h == own ? 2407 + 5 * own : 0) : 2407 + 5 * own;   /* the model's radio has 1 to 11, and 12 disabled */
    CHECK(at(2407 + 5 * h, own, -1) == want, "network on %d heard on %d: %u", own, h, g_nbss ? g_bss[0].freq : 0); CHECK(at(2407 + 5 * h, -1, own) == want, "the same from HT operation"); }
  CHECK(at(2432, 6, 9) == 2437, "the first element counts"); CHECK(at(2432, -1, -1) == 2432, "nothing said"); CHECK(at(2437, 14, -1) == 0, "14"); CHECK(at(2437, 0, -1) == 0 && at(2437, 200, -1) == 0, "nonsense");
  say.dslen = 0; CHECK(at(2432, 6, -1) == 2432, "empty"); say.dslen = 2; CHECK(at(2432, 6, 7) == 2442, "damaged, then the next"); say.dslen = 1; say.htlen = 21; CHECK(at(2432, -1, 7) == 2432, "short"); say.htlen = 22;
  CHECK(at(5765, -1, 153) == 5765 && at(5765, -1, 157) == 5785 && at(5765, 36, -1) == 5180 && at(5765, -1, 99) == 5765, "5 GHz: an unknown one is ignored, not the network");
  nw_wifi_fix = 27; CHECK(at(2432, 6, -1) == 2432, "switch off"); nw_wifi_fix = 127;
  /* one network, not three; the strength of its own channel stays */
  leave(); hear(2432, 6, -1); CHECK(g_nbss == 1 && g_bss[0].signal == -47, "first heard beside"); g_bss[0].signal = -30; hear(2442, 6, -1); CHECK(g_nbss == 1 && g_bss[0].signal == -30, "beside: not taken"); hear(2437, 6, -1); CHECK(g_nbss == 1 && g_bss[0].signal == -47, "on it: taken");
  nw_wifi_fix = 0; leave(); hear(2432, 6, -1); hear(2442, 6, -1); hear(2437, 6, -1); CHECK(g_nbss == 3, "the old way"); nw_wifi_fix = 127; say.ds = -1; }
static void bands(void) {
  for (int b = 0; b < 6; b++) { if (b != 0 && b != 2 && b != 5) continue; leave(); hear(2437, -1, -1); hear(5765, -1, -1); CHECK(g_nbss == 2, "both"); g_bss[b == 5].signal = -80; nw_wifi_band = b; start(); CHECK(b ? (C.ap.freq > 4900) == (b == 5) : C.ap.freq == 5765, "band %d: %u", b, C.ap.freq); }
  leave(); hear(5765, -1, -1); nw_wifi_band = 2; start(); CHECK(done == NW_RES_NOT_FOUND && !auths, "nothing there"); nw_wifi_band = 0; }
/* A scan looks at the channels asked for: 11 and 4 there are, one is disabled. One at channels we may not use looks at all. */
static struct nw_scan_want want(int n, const u32 *mhz) { struct nw_scan_want w = { .channels = n }; memcpy(w.mhz, mhz, n * sizeof *mhz); return w; }
static void some_channels(void) {
  static const struct { int n; u32 mhz[3]; int looks, first; } at[] = { { 1, { 5765 }, 1, 5765 }, { 0, { 0 }, 15, 2412 }, { 3, { 5785, 2437, 2412 }, 3, 2412 }, { 2, { 2467, 2437 }, 1, 2437 }, { 2, { 2467, 5500 }, 15, 2412 } }; leave();
  for (unsigned i = 0; i < ARRAY_SIZE(at); i++) { struct nw_scan_want w = want(at[i].n, at[i].mhz); looked.n = -1; CHECK(!(at[i].n ? nw_wifi_scan_want(&w) : nw_wifi_scan(0, 0)), "asked"); spin(2); CHECK(looked.n == at[i].looks && looked.mhz == at[i].first && looked.names == 1, "%u: %d channels from %d, %d names", i, looked.n, looked.mhz, looked.names); nw_sta_scan_done(false); }
  struct nw_scan_want w = want(0, 0); w.names = 10; for (int i = 0; i < 10; i++) { w.length[i] = 32; memset(w.name[i], 'a' + i, 32); } CHECK(!nw_wifi_scan_want(&w), "ten names"); spin(2); CHECK(looked.names == 11 && !strcmp(looked.last, "jjjjjjjjjjjjjjjjjjjjjjjjjjjjjjjj"), "%d names, %s", looked.names, looked.last); nw_sta_scan_done(false);
  w.names = 11; CHECK(nw_wifi_scan_want(&w) == -1, "eleven"); w.names = 1; w.length[0] = 33; CHECK(nw_wifi_scan_want(&w) == -1, "too long"); w.length[0] = 0; CHECK(nw_wifi_scan_want(&w) == -1, "empty"); w.names = 0; w.channels = 65; CHECK(nw_wifi_scan_want(&w) == -1, "65 channels"); }
/* Only what lies on the visited channels is looked for again; a minute later the rest is gone too. */
static void list_stays(void) {
  leave(); hear(2437, -1, -1); hear(5765, -1, -1); CHECK(g_nbss == 2, "both"); u32 five = 5765; struct nw_scan_want w = want(1, &five); nw_wifi_scan_want(&w); spin(2);
  CHECK(g_nbss == 1 && g_bss[0].freq == 2437 && nw_wifi_stats.bss_seen == 1, "the other channel's network stays"); CHECK(!g_bss[1].freq, "the place is empty"); hear(5765, -1, -1); nw_sta_scan_done(false); CHECK(g_nbss == 2, "heard again");
  nw_wifi_scan((const u8 *)"abc", 3); spin(2); CHECK(looked.names == 2 && !strcmp(looked.last, "abc"), "one name"); CHECK(!g_nbss, "a scan of all begins with nothing"); nw_sta_scan_done(false); hear(2437, -1, -1); g_ms += 60001; nw_wifi_scan_want(&w); spin(2); CHECK(!g_nbss, "too old"); nw_sta_scan_done(false); }
/* A scan while connected fills the list too, and the connection does not notice. Without a scan the others on the channel are not kept. */
static void scan_while_connected(void) {
  whole(5765); u32 two = 2437; hear(2437, -1, -1); CHECK(g_nbss == 1, "nobody asked"); hear(5765, -1, -1);
  nw_wifi_scan(0, 0); spin(2); CHECK(!g_nbss && g_scan_running, "begins with nothing"); hear(2437, -1, -1); hear(5765, -1, -1); CHECK(g_nbss == 2, "both heard: %d", g_nbss); nw_sta_scan_done(false);
  struct nw_bss_info b; CHECK(!nw_wifi_bss_get(1, &b) && b.freq_mhz == 5765 && b.ssid_len == strlen(SSID), "our own too");
  struct nw_scan_want w = want(1, &two); nw_wifi_scan_want(&w); spin(2); CHECK(g_nbss == 1 && g_bss[0].freq == 5765, "ours stays"); hear(2437, -1, -1); nw_sta_scan_done(false); CHECK(g_nbss == 2, "and the other");
  CHECK(C.state == NW_STA_UP && C.ap.freq == 5765 && !lost && vdev_up, "still connected"); leave(); }
/* A network without a password: joined only when asked for as that, and never instead of a protected one. */
static int heard(const u8 *to, const u8 *from, unsigned type, u32 flags) {
  int before = delivered; struct sk_buff *skb = alloc_skb(200, 0); skb_put_data(skb, to, 6); skb_put_data(skb, from, 6); u8 rest[40] = { type >> 8, type }; skb_put_data(skb, rest, 40);
  rx(skb, RX_FLAG_8023 | flags); return delivered - before; }
static int say_something(void) { u8 f[60] = { 0 }; memset(f, 0xff, 6); memcpy(f + 6, STA, 6); f[12] = 8; f[13] = 6; return nw_wifi_tx(f, sizeof f); }
static void ask_open(void) { memset(&sent, 0, sizeof sent); nw_wifi_connect_open((const u8 *)SSID, strlen(SSID), 0); spin(5); }
static void open_network(void) {
  static const u8 all[6] = { 255, 255, 255, 255, 255, 255 }, other[6] = { 0x02, 1, 2, 3, 4, 5 }; const u32 good = RX_FLAG_DECRYPTED | RX_FLAG_PN_VALIDATED;
  CHECK(nw_wifi_connect((const u8 *)SSID, strlen(SSID), 0, 0, 0) == -1 && nw_wifi_connect_pmk((const u8 *)SSID, strlen(SSID), 0, 0) == -1 && nw_wifi_connect_open(0, 0, 0) == -1, "a password that is missing is not none");
  for (int five = 0; five < 2; five++) {
    leave(); plain = 1; hear(five ? 5765 : 2437, -1, -1); data_out = data_clear = 0; CHECK(say_something() && !data_out, "not before the link"); ask_open();
    CHECK(done == NW_RES_OK && C.state == NW_STA_UP && !C.secure && vdev_up && !sent.info, "joined: %d", done); IS("rates 0>1 info auth 1>2 assoc 2>3 rates* up 3>4 ");
    CHECK(!say_something() && data_out == 1 && data_clear == 1, "sent without a key");
    CHECK(heard(STA, other, 0x800, 0) == 1 && heard(all, other, 0x806, 0) == 1, "for us and for everybody"); CHECK(!heard(all, STA, 0x806, 0), "our own words"); CHECK(!heard(other, AP, 0x800, 0), "for another");
    CHECK(!heard(STA, other, 0x800, good), "a key nobody has"); CHECK(!mcast(1, 5), "nor a group key");
    ap.idx = 1; new_gtk(1); { unsigned was = nw_wifi_rekey; nw_wifi_rekey = 3; msg1(0x8a, 0); msg1(0x8a, 1); spin(5); nw_wifi_rekey = was; } CHECK(!sent.info && !lost && C.state == NW_STA_UP && !C.ptk_ready, "nobody starts a key exchange here");
    trace[0] = 0; nw_wifi_disconnect(); spin(5); IS("bye flush 4>3 3>2 2>1 1>0 down "); CHECK(say_something() && data_out == 1, "nothing after the link"); }
  /* the password's owner asks: the network without one is not it, however strong; and the other way round */
  leave(); plain = 1; hear(2437, -1, -1); start(); CHECK(done == NW_RES_NOT_FOUND && !auths, "asked with a password, there is only one without");
  for (int k = 0; k < 4; k++) if (k != 1) { leave(); plain = k; hear(2437, -1, -1); ask_open(); CHECK(done == NW_RES_NOT_FOUND && !auths, "asked without, there is kind %d", k); }
  for (int with = 0; with < 2; with++) { leave(); plain = 0; hear(2437, -1, -1); plain = 1; hear(5765, -1, -1); CHECK(g_nbss == 2, "both"); g_bss[with ? 0 : 1].signal = -80; plain = !with; if (with) start(); else ask_open();
    CHECK(auths == 1 && C.ap.freq == (with ? 2437 : 5765) && C.secure == with, "the right one of two, with %d: %u", with, C.ap.freq); }
  /* with a password nothing in the clear is taken */
  plain = 0; whole(5765); data_out = data_clear = 0; CHECK(!say_something() && data_out == 1 && !data_clear, "with the key"); CHECK(heard(STA, other, 0x800, good) == 1, "decrypted");
  CHECK(!heard(STA, other, 0x800, 0) && !heard(all, other, 0x806, 0) && !heard(STA, other, 0x800, RX_FLAG_DECRYPTED), "in the clear, or an old number"); leave(); }
/* What the radio can do is not what we do: whichever way it can save an antenna, the access point hears that both listen. The rest is as the radio says. */
static void both_antennas(void) {
  for (int five = 0; five < 2; five++) { struct ieee80211_sta_ht_cap *h = &g_hw->wiphy->bands[five ? NL80211_BAND_5GHZ : NL80211_BAND_2GHZ]->ht_cap, was = *h;
    whole(five ? 5765 : 2437); CHECK(said_ht == -1, "a radio without it says nothing");
    for (int saves = 0; saves < 4; saves++) { h->ht_supported = true; h->cap = IEEE80211_HT_CAP_SGI_20 | IEEE80211_HT_CAP_LDPC_CODING | saves << IEEE80211_HT_CAP_SM_PS_SHIFT; h->mcs.rx_mask[0] = h->mcs.rx_mask[1] = 0xff;
      whole(five ? 5765 : 2437); CHECK(said_ht == (IEEE80211_HT_CAP_SGI_20 | IEEE80211_HT_CAP_LDPC_CODING | WLAN_HT_CAP_SM_PS_DISABLED << IEEE80211_HT_CAP_SM_PS_SHIFT), "radio %d, we say %x", saves, said_ht); }
    leave(); *h = was; } }
/* The network's own rules for sending reach the radio, and only sensible ones; each packet goes out as its kind. */
static int kind(unsigned k) { u8 f[60] = { 0 }; memset(f, 0xff, 6); memcpy(f + 6, STA, 6); f[12] = 8; number = -1; nw_wifi_kind(k); CHECK(!nw_wifi_tx(f, sizeof f), "sent"); int n = number; CHECK(!nw_wifi_tx(f, sizeof f) && (number == 0 || rules.closed), "only that one"); return n; }
static void set_wmm(int count, const u8 r[16]) { wmm[8] = count; memcpy(wmm + 10, r, 16); says_wmm = 1; }
#define RADIO(vo, vi, be, bk) CHECK(!strcmp(radio.q[0], vo) && !strcmp(radio.q[1], vi) && !strcmp(radio.q[2], be) && !strcmp(radio.q[3], bk), "%s %s %s %s", radio.q[0], radio.q[1], radio.q[2], radio.q[3])
#define PLAIN "2/15/1023/0"
static void rules_asked(void) {
  static const u8 usual[16] = { 0x03, 0xa4, 0, 0, 0x27, 0xa4, 0, 0, 0x42, 0x43, 94, 0, 0x62, 0x32, 47, 0 }, other[16] = { 0x62, 0x32, 0x2f, 1, 0x37, 0xa4, 0, 0, 0x41, 0x43, 94, 0, 0x13, 0xa5, 0, 0 };
  static const u8 gap[16] = { 0x03, 0xa4, 0, 0, 0x03, 0xa4, 0, 0, 0x42, 0x43, 94, 0, 0x62, 0x32, 47, 0 }, wrong[16] = { 0x03, 0x4a, 0, 0, 0x27, 0xa4, 0, 0, 0x42, 0x43, 94, 0, 0x62, 0x32, 47, 0 };
  leave(); more = 0x420; erp = 0; set_wmm(1, usual); whole(2437); RADIO("2/3/7/47", "2/7/15/94", "3/15/1023/0", "7/15/1023/0"); CHECK(said_wmm && C.sta->wme, "we know kinds"); CHECK((said_caps & 0x420) == 0x420, "%x", said_caps);
  CHECK(!radio.warn && radio.quick && radio.slot, "nobody old here"); CHECK(kind(0) == 0 && kind(1) == 1 && kind(2) == 5 && kind(3) == 6 && kind(4) == 0 && kind(~0u) == 0, "kinds");
  calls = 0; told = 0; beacon(); beacon(); CHECK(!calls && !told, "nothing new"); set_wmm(2, other); beacon(); CHECK(calls == 4, "changed"); RADIO("2/3/7/303", "2/7/15/94", "3/31/1023/0", "7/15/1023/0");
  CHECK(kind(3) == 6 && kind(2) == 5 && kind(1) == 1 && kind(0) == 1, "both lower ones only on request: background stays"); { u8 r[16]; memcpy(r, usual, 16); r[12] |= 0x10; set_wmm(3, r); beacon(); CHECK(kind(3) == 5 && kind(2) == 5 && !kind(0), "voice on request"); r[8] |= 0x10; set_wmm(4, r); beacon(); CHECK(!kind(3) && !kind(2), "and video"); }
  erp = 2; told = 0; beacon(); CHECK(told == BSS_CHANGED_ERP_CTS_PROT && radio.warn && radio.quick, "somebody old"); erp = 6; told = 0; beacon(); CHECK(told == BSS_CHANGED_ERP_PREAMBLE && !radio.quick, "somebody very old"); more = 0x20; told = 0; beacon(); CHECK(told == BSS_CHANGED_ERP_SLOT && !radio.slot, "long slots");
  says_wmm = 0; calls = 0; beacon(); CHECK(!calls, "a beacon without them changes nothing"); { struct { u8 b[12]; } s = { { 0 } }; for (unsigned n = 0; n < 12; n++) rules_beacon(s.b, n); CHECK(!calls, "short"); }
  /* the next network has nothing of this one, and nothing that makes no sense counts */
  erp = -1; more = 0; whole(5765); RADIO(PLAIN, PLAIN, PLAIN, PLAIN); CHECK(!said_wmm && !C.sta->wme && !(said_caps & 0x20), "it knows no kinds"); CHECK(!radio.warn && !radio.quick && radio.slot, "5 GHz has nobody old"); CHECK(!kind(3) && !kind(1), "one kind");
  set_wmm(1, gap); whole(5765); RADIO(PLAIN, PLAIN, PLAIN, PLAIN); set_wmm(1, wrong); whole(5765); RADIO(PLAIN, PLAIN, PLAIN, PLAIN); CHECK(strstr(lines, "make no sense") && said_wmm, "said"); wmm[7] = 2; whole(5765); CHECK(!said_wmm, "an unknown version"); wmm[7] = 1;
  set_wmm(1, usual); wmm[1] = 23; whole(5765); CHECK(!said_wmm, "too short"); wmm[1] = 24;
  { u8 r[16]; memcpy(r, usual, 16); r[0] = 0; set_wmm(1, r); whole(5765); RADIO("2/3/7/47", "2/7/15/94", "2/15/1023/0", "7/15/1023/0");
    r[1] = 0xa5; set_wmm(1, r); whole(5765); RADIO("2/3/7/47", "2/7/15/94", "2/31/1023/0", "7/15/1023/0"); }   /* another network, with the number of the one before */
  nw_wifi_fix = 31; calls = 0; whole(2437); CHECK(!calls && radio.slot && C.sta->wme && !kind(3), "switched off"); beacon(); CHECK(!calls, "switched off"); nw_wifi_fix = 127; leave(); says_wmm = 0; }
/* Wi-Fi 6 when both can, and with what both can. */
static struct ieee80211_sband_iftype_data ours6[2];
#define PEER C.sta->deflink.he_cap
static void wifi6(void) {
  static const u8 usual[16] = { 0x03, 0xa4, 0, 0, 0x27, 0xa4, 0, 0, 0x42, 0x43, 94, 0, 0x62, 0x32, 47, 0 };
  struct ieee80211_sta_he_cap *o = &ours6[1].he_cap; const typeof(six) good = six; struct ieee80211_supported_band *five = g_hw->wiphy->bands[NL80211_BAND_5GHZ], *two = g_hw->wiphy->bands[NL80211_BAND_2GHZ]; const typeof(*five) was5 = *five, was2 = *two;
  for (int i = 0; i < 2; i++) { ours6[i].types_mask = BIT(NL80211_IFTYPE_STATION); struct ieee80211_sta_he_cap *h = &ours6[i].he_cap; h->has_he = true; memcpy(&h->he_cap_elem, "\x03\0\0\x18\0\0" "\x4c\x20\x02\xc0\x6f\x1b\x80\x18\xca\0\0", 17);
    h->he_mcs_nss_supp = (struct ieee80211_he_mcs_nss_supp){ cpu_to_le16(0xfffa), cpu_to_le16(0xfffa), cpu_to_le16(0xfffa), cpu_to_le16(0xfffa), cpu_to_le16(0xffff), cpu_to_le16(0xffff) }; memcpy(h->ppe_thres, "\x39\x1c\xc7\x71\x1c\x07", 6);
    struct ieee80211_supported_band *b = i ? five : two; ieee80211_set_sband_iftype_data(b, (&ours6[i])); b->n_iftype_data = 1; b->ht_cap.ht_supported = b->vht_cap.vht_supported = true; b->ht_cap.mcs.rx_mask[0] = b->ht_cap.mcs.rx_mask[1] = 255; b->ht_cap.cap = 0x9ef; b->vht_cap.vht_mcs.rx_mcs_map = b->vht_cap.vht_mcs.tx_mcs_map = cpu_to_le16(0xfffa); }
  set_wmm(1, usual); six.on = 127; calls_mu = 0; color = -1; told = 0; whole(5765); const struct ieee80211_bss_conf *b = &g_vif->bss_conf;
  CHECK(PEER.has_he && b->he_support && C.sta->deflink.rx_nss == 2 && g_width == NL80211_CHAN_WIDTH_80, "Wi-Fi 6, width %d, %d streams", g_width, C.sta->deflink.rx_nss);
  CHECK(said_he[0] == 255 && said_he[1] == 1 + 17 + 4 + 6 && said_he[2] == 35 && said_he[9] == 0x44 && !memcmp(said_he + 20, "\xfa\xff\xfa\xff\x39", 5), "what we say: %d bytes, width %x", said_he[1], said_he[9]);
  CHECK(calls_mu == 4 && color == 0x29 && b->he_oper.params == 0x29003414 && b->he_oper.nss_set == 0xfffc && b->htc_trig_based_pkt_ext == 4 && b->frame_time_rts_th == 0x341 && b->he_bss_color.enabled, "its rules: color %x, %x %x %x", color, b->he_oper.params, b->htc_trig_based_pkt_ext, b->frame_time_rts_th);
  CHECK(PEER.he_mcs_nss_supp.rx_mcs_80 == 0xfffa && PEER.he_mcs_nss_supp.rx_mcs_160 == 0xffff && !memcmp(PEER.ppe_thres, "\x39\x1c\xc7\x71\x1c\x07", 6), "what both can"); CHECK(ba_limit() == 256, "window"); calls = 0; beacon(); CHECK(!calls, "nothing new"); six.e[4][3] = 4; beacon(); CHECK(calls == 4, "new rules for many"); six = good;
  /* less on either side */
  six.on = 127; o->he_mcs_nss_supp.tx_mcs_80 = cpu_to_le16(0xfffd); whole(5765); CHECK(PEER.has_he && PEER.he_mcs_nss_supp.rx_mcs_80 == 0xfffd && PEER.he_mcs_nss_supp.tx_mcs_80 == 0xfffa, "our sending"); o->he_mcs_nss_supp.tx_mcs_80 = cpu_to_le16(0xfffa);
  six.e[2][20] = 0xfe; whole(5765); CHECK(PEER.has_he && PEER.he_mcs_nss_supp.rx_mcs_80 == 0xfffe, "one stream there"); six = good; six.on = 95; six.e[6][3] = 0; whole(5765); CHECK(PEER.has_he && !(said_he[9] & 0x1c) && g_width == NL80211_CHAN_WIDTH_20, "narrow: %x", said_he[9]);
  six.on = 93; six.e[6][2] = 6; whole(2437); CHECK(PEER.has_he && !(said_he[9] & 0x1a), "2.4 GHz"); six = good; six.on = 127;
#define NONE(why) do { whole(5765); CHECK(!C.sta->deflink.he_cap.has_he && !g_vif->bss_conf.he_support && !said_he[0] && ba_limit() == 64, why); six = good; six.on = 127; } while (0)
  six.on = 127 & ~4; NONE("it has none"); six.on = 127 & ~8; NONE("without its rules"); six.on = 127 & ~1; NONE("without n"); six.on = 127 & ~2; NONE("without ac"); says_wmm = 0; NONE("without kinds"); says_wmm = 1;
  six.e[2][20] = 0xff; NONE("not one stream"); six.e[3][7] = 0; NONE("it asks everybody for four streams and has two"); six.e[3][7] = 0xfe; six.e[2][20] = six.e[2][22] = 0xfa; o->he_mcs_nss_supp.rx_mcs_80 = cpu_to_le16(0xfffd); NONE("it asks for more than we have"); o->he_mcs_nss_supp.rx_mcs_80 = cpu_to_le16(0xfffa);
  six.e[2][1] = 27; NONE("its padding is cut off"); six.e[2][1] = 22; NONE("all of its padding is missing"); six.e[2][1] = 21; NONE("half its steps"); nw_wifi_fix = 63; NONE("switched off"); nw_wifi_fix = 127;
  six.e[3][7] = six.e[3][8] = 0; whole(5765); CHECK(PEER.has_he, "all zeroes is a known mistake"); six = good; six.on = 127; six.e[3][6] = 0xa9; color = -1; whole(5765); CHECK(PEER.has_he && color == -1, "its color is off"); six = good;
  six.on = 127; six.refuses = 1; color = -1; whole(5765); CHECK(said_he[0] && !PEER.has_he && !g_vif->bss_conf.he_support && color == -1 && ba_limit() == 64, "refused in the answer"); six.refuses = 0;
  whole(5765); CHECK(PEER.has_he, "and again"); six.on = 0; whole(5765); CHECK(!PEER.has_he && !g_vif->bss_conf.he_support && !said_he[0], "nothing of it in the next one"); leave(); says_wmm = 0; *five = was5; *two = was2; }
static void words(void) {   /* the reports have no names and no addresses */
  char addr[32]; snprintf(addr, sizeof addr, "%02x:%02x", AP[4], AP[5]); CHECK(strstr(lines, "join 1 on ") && strstr(lines, "failed in step authentication") && strstr(lines, "failed in step keys") && strstr(lines, "succeeded in step up"), "lines");
  CHECK(!strstr(lines, SSID) && !strstr(lines, PASS) && !strcasestr(lines, addr) && !strcasestr(lines, "1122334455"), "private"); char *s; for (unsigned n = 1; n < 400; n += 3) { s = malloc(n); nw_wifi_join_text(s, n); CHECK(strlen(s) < n, "text"); free(s); }
  s = malloc(640); CHECK(nw_wifi_join_text(s, 640) < 300 && !strstr(s, SSID), "text"); printf("  %s\n", s); free(s);
  char *p = strstr(lines, "failed in step auth"); while (p > lines && p[-1] != '\n') p--; printf("  %.*s\n", (int)strcspn(p, "\n"), p); }

int main(void) {
  lx_plat = &plat; lx_root_init(); setvbuf(stdout, 0, _IOLBF, 0);
  static struct ieee80211_supported_band two, five; static struct ieee80211_channel c2[12], c5[4]; static struct ieee80211_rate rates_all[12]; static const int br[12] = { 10, 20, 55, 110, 60, 90, 120, 180, 240, 360, 480, 540 };
  for (int i = 0; i < 12; i++) rates_all[i].bitrate = br[i]; for (int i = 0; i < 12; i++) c2[i].center_freq = 2412 + 5 * i; c2[11].flags = IEEE80211_CHAN_DISABLED;
  static const int f5[4] = { 5180, 5765, 5785, 5825 }; for (int i = 0; i < 4; i++) { c5[i].center_freq = f5[i]; c5[i].band = NL80211_BAND_5GHZ; }
  two.channels = c2; two.n_channels = 12; two.bitrates = rates_all; two.n_bitrates = 12; five.channels = c5; five.n_channels = 4; five.bitrates = rates_all + 4; five.n_bitrates = 8;
  struct ieee80211_hw *hw = ieee80211_alloc_hw_nm(64, &ops, "t"); hw->wiphy->bands[NL80211_BAND_2GHZ] = &two; hw->wiphy->bands[NL80211_BAND_5GHZ] = &five; hw->sta_data_size = 64; hw->vif_data_size = 64; hw->chanctx_data_size = 16;
  memcpy(hw->wiphy->perm_addr, STA, 6); struct nw_wifi_events ev = { ev_scan, ev_conn, ev_lost, ev_rx }; nw_wifi_set_events(&ev);
  nw_pbkdf2_sha1(PASS, strlen(PASS), (const u8 *)SSID, strlen(SSID), 4096, ap.pmk, 32); nw_wifi_first_mhz = 5765; nw_sta_ready(hw); spin(5); CHECK(looked.n == 1 && looked.mhz == 5765, "the first scan"); nw_sta_scan_done(false);
#define RUN(t) do { int c = checks; t(); printf("PASS %-15s %d checks\n", #t, checks - c); } while (0)
  RUN(order); RUN(who_leaves); RUN(rates); RUN(ghosts); RUN(channels); RUN(bands); RUN(some_channels); RUN(list_stays); RUN(scan_while_connected); RUN(open_network); RUN(both_antennas); RUN(rules_asked); RUN(wifi6); RUN(words); return 0; }
