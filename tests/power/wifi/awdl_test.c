// SPDX-License-Identifier: BSD-2-Clause-Patent
/* kern.pong_awdl from the worker's calls down to the radio's commands: Awdl.cpp, UniXNU's bridge and protocol, Awdl.c, and ath11k's mac.c,
 * wmi.c and dp_rx.c as the build changes them, against a made-up firmware and one made-up neighbour. No real addresses or services. */
#include "dp_rx.c"
#include "mac.h"
#include "hw.h"
#include "nw_mac80211.h"
#include "nw_abi.h"
#include "nw_awdl_proto.h"
#include "nw_awdl_bridge.h"
#include "Awdl.h"
int pong_awdl_send(const struct cfg80211_mgmt_tx_params *, u64 *); void pong_awdl_flush(void);
#include "lx_plat.h"
#undef printf
int printf(const char *, ...); int puts(const char *); void abort(void); void exit(int); void *malloc(size_t); void *calloc(size_t, size_t); void free(void *); char *strstr(const char *, const char *); u32 arc4random(void);
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL line %d (%s): ", __LINE__, part); printf(__VA_ARGS__); printf("\n"); last_words(); exit(1); } } while (0)
static void last_words(void);
static const char *part = ""; int pong_awdl_text(char *, unsigned);

/* ---- the platform ---- */
static u64 us = 5000000; static char said[1 << 20]; static unsigned said_n;
u64 test_ns(void) { return us * 1000; }
static void firmware(void);
static u64 p_now(void) { return us / 1000; } static void p_sleep(unsigned n) { us += n * 1000; firmware(); }
static void p_log(int l, const char *s) { if (said_n + 300 < sizeof said) said_n += scnprintf(said + said_n, 300, "%s\n", s); }
static void last_words(void) { char c[1024]; pong_awdl_text(c, sizeof c); printf("%s\n---- log\n%s", c, said + (said_n > 2500 ? said_n - 2500 : 0)); }
void IOLog(const char *f, ...) { char b[300]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); p_log(6, b); }
static void p_halt(void) { printf("halt\n"); abort(); } static void *p_alloc(size_t n) { return malloc(n); } static void p_free(void *p) { free(p); }
static void *p_dma_alloc(size_t n, u64 *b) { void *p = calloc(1, n); *b = (u64)p; return p; } static void p_dma_free(size_t n, void *p, u64 b) { free(p); } static u64 p_dma_map(void *p, size_t n, int d) { return (u64)p; } static void p_dma_sync(u64 b, size_t n, int d) {}
static const struct lx_platform plat = { .dma_alloc = p_dma_alloc, .dma_free = p_dma_free, .dma_map = p_dma_map, .dma_sync = p_dma_sync, .now_ms = p_now, .sleep_ms = p_sleep, .poll = firmware, .log = p_log, .halt = p_halt, .alloc = p_alloc, .free = p_free };
unsigned nw_wifi_fix = 31, nw_wifi_own_round, nw_wifi_full_waits, nw_wifi_sweeps, nw_wifi_vector_pumps, nw_wifi_data_acked, nw_wifi_data_unacked, nw_wifi_peer_seen;
void nw_wifi_rx_error(unsigned a, unsigned b) {} void nw_wifi_tx_seen(void) {}
unsigned nw_wifi_join_acked[2], nw_wifi_answer_acked[2]; u64 nw_wifi_m4_cookie;
unsigned PongWifiVectors(void) { return 0; } unsigned PongWifiPollMs(void) { return 1; } int nw_wifi_may_say(const void *f) { return 1; }
void pong_ath11k_wmi_submitted(u32 id) {} void ath11k_ce_byte_swap(void *p, u32 n) {}
void ath11k_warn(struct ath11k_base *ab, const char *f, ...) { char b[300]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); p_log(4, b); }
void ath11k_err(struct ath11k_base *ab, const char *f, ...) { char b[300]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); p_log(3, b); }
void ath11k_info(struct ath11k_base *ab, const char *f, ...) {}
int ath11k_fw_pre_init(struct ath11k_base *b) { return 0; }

/* ---- the station, and the two calls to macOS's side ---- */
static unsigned air, home = 5180, frames;
unsigned nw_sta_air(unsigned *mhz, unsigned *n) { *mhz = air & 1 ? home : 0; *n = frames; return air; }
void nw_wifi_awdl_yield(int);
static const u8 station_mac[6] = { 0, 1, 1, 1, 1, 1 }, self[6] = { 2, 1, 1, 1, 1, 1 }, other[6] = { 2, 9, 9, 9, 9, 9 }, bss[6] = { 0, 0x25, 0, 0xff, 0x94, 0x73 }, all[6] = { 255, 255, 255, 255, 255, 255 };
static unsigned started, powered = 9, ports, kicks, given; static u8 last_eth[1600]; static size_t last_len; static bool no_port;
void sheng_wifi_awdl_start(const u8 *mac) { started++; } void sheng_wifi_awdl_radio_power(int on) { powered = on; }
bool pong_awdl_port(u8 *mac) { if (no_port) return false; ports++; memcpy(mac, self, 6); return true; }
void pong_awdl_port_grant(bool on) {} void pong_wifi_kick(void) { kicks++; }
static void eth_in(const u8 *f, size_t n) { given++; last_len = n; memcpy(last_eth, f, min_t(size_t, n, sizeof last_eth)); }
static const struct nw_wifi_awdl_events events = { .rx = eth_in };
extern unsigned pong_awdl; int pong_awdl_set(unsigned); int pong_awdl_text(char *, unsigned); void pong_awdl_turn(bool); unsigned pong_awdl_wait(unsigned);
int pong_awdl_configure(int, u32, const u8 *); int pong_awdl_set_chanseq(const u16 *, size_t); int pong_awdl_set_service_tlvs(const u8 *, size_t); int pong_awdl_tx(const u8 *, size_t);
void pong_awdl_set_events(const struct nw_wifi_awdl_events *); int pong_awdl_may(u32); void pong_awdl_country(char *);

/* ---- the firmware ---- */
static struct ath11k_base *ab; static struct ath11k *ar; static void (*to_driver)(struct ath11k_base *, struct sk_buff *);
static struct { u64 at; u32 event, tag, n; u32 word[8]; bool scan; } soon[256];
static struct { u64 from, until; u32 mhz; } visit;     /* where the radio is, home otherwise */
static struct { unsigned commands, scans, stops, made, gone, psf, mif, data, multicast, tagged, off; u64 away; u32 seen[4]; } fw;
static enum { Fine, Mute, NoArrival, Fails, Short } mood; static unsigned vdevs, latency = 4;
static void soon_(u64 wait_us, u32 event, u32 tag, bool scan, unsigned n, const u32 *word) {
  for (unsigned i = 0; i < ARRAY_SIZE(soon); i++) if (!soon[i].at) { soon[i].at = us + wait_us + 1; soon[i].event = event; soon[i].tag = tag; soon[i].n = n; soon[i].scan = scan; memcpy(soon[i].word, word, n * 4); return; }
  CHECK(0, "too many events"); }
static struct sk_buff *event_skb(u32 event, const void *body, size_t n) { struct sk_buff *s = alloc_skb(n + 64, GFP_KERNEL); struct wmi_cmd_hdr h = { .cmd_id = FIELD_PREP(WMI_CMD_HDR_CMD_ID, event) }; skb_put_data(s, &h, sizeof h); skb_put_data(s, body, n); return s; }
static void scan_event(u64 wait_us, u32 type, u32 reason, u32 mhz, u32 vdev) { u32 w[7] = { type, reason, mhz, 0, ATH11K_SCAN_ID, vdev, 0 }; soon_(wait_us, WMI_SCAN_EVENTID, WMI_TAG_SCAN_EVENT, true, 7, w); }
static void firmware(void) {
  static bool inside; if (inside || !to_driver) return; inside = true;
  for (;;) { int first = -1; for (unsigned i = 0; i < ARRAY_SIZE(soon); i++) if (soon[i].at && soon[i].at <= us && (first < 0 || soon[i].at < soon[first].at)) first = i;
    if (first < 0) break;
    u32 b[9] = { FIELD_PREP(WMI_TLV_TAG, soon[first].tag) | FIELD_PREP(WMI_TLV_LEN, soon[first].n * 4) }; memcpy(b + 1, soon[first].word, soon[first].n * 4);
    soon[first].at = 0; to_driver(ab, event_skb(soon[first].event, b, 4 + soon[first].n * 4)); }
  inside = false; }
static bool away(void) { return visit.mhz && us >= visit.from && us < visit.until; }
static void sent(u32 id, const u32 *w) {
  const struct wmi_mgmt_send_cmd *c = (const void *)w; const u8 *f = (const u8 *)w + sizeof *c + 4; const bool data = f[0] == 0x08 || f[0] == 0x88;
  CHECK(away() && visit.mhz == c->chanfreq, "a frame for %u MHz with the radio at %u", c->chanfreq, away() ? visit.mhz : 0);
  CHECK(nw_wifi_awdl_allowed(c->chanfreq), "sent on %u MHz", c->chanfreq);
  CHECK(!memcmp(f + 16, bss, 6) && !memcmp(f + 10, self, 5) && !(f[1] & 0x43), "AWDL's header"); CHECK(f[22] || f[23], "a number");
  if (id == WMI_OFFCHAN_DATA_TX_SEND_CMDID) { CHECK(FIELD_GET(WMI_TLV_TAG, w[0]) == WMI_TAG_OFFCHAN_DATA_TX_SEND_CMD && data && !(f[4] & 1), "the data command"); fw.tagged++; }
  if (data) { fw.data++; fw.multicast += f[4] & 1; } else { CHECK(f[0] == 0xd0 && f[24] == 127 && f[28] == 8, "an action frame"); f[30] == 3 ? fw.mif++ : fw.psf++; }
  u32 done[3] = { c->desc_id, 0, 0 }; if (id == WMI_OFFCHAN_DATA_TX_SEND_CMDID) soon_(900, WMI_OFFCHAN_DATA_TX_COMPLETION_EVENTID, WMI_TAG_OFFCHAN_DATA_TX_COMPL_EVENT, false, 3, done);
  else { u32 d[5] = { c->desc_id, 0, 0, 0, 0 }; soon_(900, WMI_MGMT_TX_COMPLETION_EVENTID, WMI_TAG_MGMT_TX_COMPL_EVENT, false, 5, d); } }
int ath11k_htc_send(struct ath11k_htc *htc, enum ath11k_htc_ep_id eid, struct sk_buff *skb) {
  const u32 id = FIELD_GET(WMI_CMD_HDR_CMD_ID, *(u32 *)skb->data), *w = (const void *)(skb->data + 4); fw.commands++;
  CHECK(pong_awdl || id == WMI_VDEV_DELETE_CMDID || id == WMI_STOP_SCAN_CMDID, "command %x with the switch off", id);
  if (id == WMI_VDEV_CREATE_CMDID) { const struct wmi_vdev_create_cmd *c = (const void *)w; CHECK(c->vdev_id == 1 && c->vdev_type == WMI_VDEV_TYPE_STA && c->vdev_subtype == WMI_VDEV_SUBTYPE_P2P_DEVICE && !vdevs, "the second interface"); vdevs++; fw.made++; }
  else if (id == WMI_VDEV_DELETE_CMDID) { u32 v = 1; CHECK(vdevs && !away(), "deleted at home"); vdevs--; fw.gone++; soon_(300, WMI_VDEV_DELETE_RESP_EVENTID, WMI_TAG_VDEV_DELETE_RESP_EVENT, false, 1, &v); }
  else if (id == WMI_START_SCAN_CMDID) { const struct wmi_start_scan_cmd *c = (const void *)w; const u32 mhz = w[sizeof *c / 4 + 1], need = WMI_SCAN_FILTER_PROMISCUOS | WMI_SCAN_OFFCHAN_MGMT_TX | WMI_SCAN_OFFCHAN_DATA_TX | WMI_SCAN_FLAG_PASSIVE;
    CHECK(vdevs && c->vdev_id == 1 && c->num_chan == 1 && !c->num_ssids && (c->scan_ctrl_flags & need) == need, "a visit: flags %x", c->scan_ctrl_flags);
    CHECK(c->dwell_time_passive >= 16 && c->dwell_time_passive <= 512 && c->max_scan_time == c->dwell_time_passive + 16, "%u of %u ms", c->dwell_time_passive, c->max_scan_time);
    CHECK(!(air & 6), "a visit while the station scans or joins"); CHECK(nw_wifi_awdl_allowed(mhz), "a visit to %u MHz", mhz); CHECK(!visit.mhz || us >= visit.until, "two visits");
    fw.scans++; fw.seen[mhz == 2437 ? 0 : mhz == 5220 ? 1 : mhz == 5745 ? 2 : 3]++; visit.mhz = 0; const u64 stay = c->dwell_time_passive * 1000ull;
    if (mood == Mute) return ({ kfree_skb(skb); 0; });
    if (mood == Fails) scan_event(500, WMI_SCAN_EVENT_START_FAILED, 0, 0, 1);
    else { scan_event(300, WMI_SCAN_EVENT_STARTED, 0, 0, 1); if (mood == NoArrival) scan_event(200000, WMI_SCAN_EVENT_COMPLETED, 0, 0, 1);
      else { visit.from = us + latency * 1000; visit.until = visit.from + (mood == Short ? 9000 : stay); visit.mhz = mhz; fw.away += stay; scan_event(latency * 1000, WMI_SCAN_EVENT_FOREIGN_CHAN, 0, mhz, 1); scan_event(visit.until - us, WMI_SCAN_EVENT_COMPLETED, 0, 0, 1); } } }
  else if (id == WMI_STOP_SCAN_CMDID) { fw.stops++; for (unsigned i = 0; i < ARRAY_SIZE(soon); i++) if (soon[i].scan) soon[i].at = 0; if (visit.until > us) fw.away -= min_t(u64, visit.until - us, visit.until - visit.from); visit.mhz = 0;
    if (mood != Mute) scan_event(300, WMI_SCAN_EVENT_COMPLETED, WMI_SCAN_REASON_CANCELLED, 0, 1); }
  else if (id == WMI_MGMT_TX_SEND_CMDID || id == WMI_OFFCHAN_DATA_TX_SEND_CMDID) sent(id, w);
  kfree_skb(skb); return 0; }
int ath11k_htc_connect_service(struct ath11k_htc *htc, struct ath11k_htc_svc_conn_req *q, struct ath11k_htc_svc_conn_resp *r) { to_driver = q->ep_ops.ep_rx_complete; r->eid = 1; r->max_msg_len = 4000; return 0; }
struct sk_buff *ath11k_htc_alloc_skb(struct ath11k_base *b, int n) { struct sk_buff *s = alloc_skb(n + 64, GFP_KERNEL); skb_reserve(s, 64); return s; }

/* ---- one radio, as after ath11k_mac_register() ---- */
static struct ieee80211_regdomain *law;     /* 2.4 GHz, 5150 to 5250, radar channels, 5725 to 5850 */
static void rule(int i, u32 from, u32 to, u32 flags) { law->n_reg_rules = i + 1; law->reg_rules[i].freq_range = (struct ieee80211_freq_range){ from * 1000, to * 1000, 80000 }; law->reg_rules[i].flags = flags; }
static void rules_are(u32 low, u32 high) { memcpy(law->alpha2, "ZZ", 2); rule(0, 2402, 2472, low); rule(1, 5150, 5250, high); rule(2, 5250, 5350, NL80211_RRF_DFS); rule(3, 5725, 5850, high); }
static struct ieee80211_channel two[] = { { .center_freq = 2412 }, { .center_freq = 2437 } }, five[] = { { .center_freq = 5180 }, { .center_freq = 5200 }, { .center_freq = 5220 }, { .center_freq = 5260 }, { .center_freq = 5745 }, { .center_freq = 5785 } };
static void radio_up(void) {
  static struct ieee80211_supported_band b2, b5; static struct device dev; ab = kzalloc(sizeof *ab + 1024, GFP_KERNEL); ab->dev = &dev; ab->hw_rev = ATH11K_HW_WCN6855_HW20; CHECK(!ath11k_core_pre_init(ab), "WCN6855");
  CHECK(ab->hw_params.interface_modes & BIT(NL80211_IFTYPE_P2P_DEVICE), "core.c has no second interface for it"); ab->num_radios = 1; ab->wmi_ab.ab = ab; ab->htc.wmi_ep_count = 1; ab->workqueue_aux = alloc_workqueue("aux", 0, 0); spin_lock_init(&ab->base_lock); INIT_LIST_HEAD(&ab->peers); mutex_init(&ab->tbl_mtx_lock);
  init_waitqueue_head(&ab->wmi_ab.tx_credits_wq); set_bit(WMI_TLV_SERVICE_OFFCHAN_TX_WMI, ab->wmi_ab.svc_map); ab->free_vdev_map = ~1ull; ab->pdevs[0].cap.tx_chain_mask = ab->pdevs[0].cap.rx_chain_mask = 3; ath11k_wmi_connect(ab);
  CHECK(!ath11k_mac_allocate(ab), "allocate"); ar = ab->pdevs[0].ar; ar->state = ATH11K_STATE_ON; ar->num_created_vdevs = 1; ar->allocated_vdev_map = 1; law = kzalloc(struct_size(law, reg_rules, 4), GFP_KERNEL); rules_are(0, 0); ab->default_regd[0] = law; idr_init(&ar->txmgmt_idr); spin_lock_init(&ar->txmgmt_idr_lock); init_waitqueue_head(&ar->txmgmt_empty_waitq);
  for (unsigned i = 0; i < ARRAY_SIZE(two); i++) two[i].band = NL80211_BAND_2GHZ; for (unsigned i = 0; i < ARRAY_SIZE(five); i++) five[i].band = NL80211_BAND_5GHZ;
  b2.channels = two; b2.n_channels = ARRAY_SIZE(two); b5.channels = five; b5.n_channels = ARRAY_SIZE(five); b5.band = NL80211_BAND_5GHZ; ar->hw->wiphy->bands[0] = &b2; ar->hw->wiphy->bands[1] = &b5;
  ar->hw->vif_data_size = sizeof(struct ath11k_vif); ar->hw->wiphy->interface_modes = ab->hw_params.interface_modes; ar->hw->wiphy->max_remain_on_channel_duration = 5000; memcpy(ar->hw->wiphy->perm_addr, station_mac, 6); rcu_assign_pointer(ab->pdevs_active[0], &ab->pdevs[0]); }

/* The worker: a turn, the radio's events, then a wait as long as Worker.h makes it */
static bool may = true; static unsigned turns; static struct nw_awdl_proto peer; static bool near; static unsigned heard_by_peer;
static void hear(const u8 *f, size_t n, u32 mhz) { struct wmi_mgmt_rx_hdr h = { .chan_freq = mhz, .channel = 6, .snr = 45, .buf_len = n, .rssi = -50 }; u8 b[1600]; u32 t = FIELD_PREP(WMI_TLV_TAG, WMI_TAG_MGMT_RX_HDR) | FIELD_PREP(WMI_TLV_LEN, sizeof h); memset(b, 0, sizeof b);
  memcpy(b, &t, 4); memcpy(b + 4, &h, sizeof h); t = FIELD_PREP(WMI_TLV_TAG, WMI_TAG_ARRAY_BYTE) | FIELD_PREP(WMI_TLV_LEN, roundup(n, 4)); memcpy(b + 4 + sizeof h, &t, 4); memcpy(b + 8 + sizeof h, f, n); to_driver(ab, event_skb(WMI_MGMT_RX_EVENTID, b, 8 + sizeof h + roundup(n, 4))); }
static void neighbour(void) { static u64 next; if (!near || us < next) return; next = us + 40000; u8 f[1500]; size_t n = 0; static unsigned k; const u32 mhz = away() ? visit.mhz : 0;
  if (!mhz) return; CHECK(!(k++ & 1 ? nw_awdl_proto_build_mif(&peer, us, f, sizeof f, &n) : nw_awdl_proto_build_psf(&peer, us, f, sizeof f, &n)), "the neighbour's frame"); hear(f, n, mhz); }
static void run(unsigned ms) { const u64 end = us + ms * 1000ull; while (us < end) { firmware(); neighbour(); while (lx_pump()) ; pong_awdl_turn(may && !(air & 8)); turns++; const unsigned w = pong_awdl_wait(may ? 50 : 300); u64 to = us + max_t(unsigned, w, 1) * 1000; for (unsigned i = 0; i < ARRAY_SIZE(soon); i++) if (soon[i].at > us && soon[i].at < to) to = soon[i].at; us = to; } }
static void zero(void) { memset(&fw, 0, sizeof fw); turns = 0; }
static u32 count(int which) { u32 n[AwdlNumbers]; nw_wifi_awdl_numbers(n); return n[which]; }
static struct nw_wifi_awdl_status state(void) { struct nw_wifi_awdl_status s; nw_wifi_awdl_status_get(&s); return s; }
static void quiet(const char *what) { run(100); zero(); run(3000); CHECK(!fw.commands && !vdevs, "%s: %u commands, %u interfaces", what, fw.commands, vdevs); }

static void off(void) { part = "off"; char t[1024]; pong_awdl_turn(true); CHECK(pong_awdl_wait(50) == 50 && pong_awdl_wait(300) == 300, "the wait"); CHECK(pong_awdl_text(t, sizeof t) > 0 && strstr(t, "switch=0"), "%s", t);
  CHECK(pong_awdl_tx(self, 60) && pong_awdl_configure(1, 1, self) && !pong_awdl_may(2437), "nothing is there"); CHECK(!nw_awdl_bridge_is_active() && !ports && !kicks, "off"); run(1000); CHECK(!fw.commands, "off, but busy");
  no_port = true; CHECK(pong_awdl_set(1) == 6 && !pong_awdl && !started, "without an address"); no_port = false; run(500); CHECK(!fw.commands, "still off"); CHECK(pong_awdl_set(4) == 22, "no such value"); }
static void idle(void) { part = "idle"; pong_awdl_set_events(&events); CHECK(!pong_awdl_set(1) && pong_awdl && started == 1 && ports == 1, "on"); quiet("interface down"); CHECK(turns < 100, "%u turns in 3 s", turns);
  CHECK(pong_awdl_may(2437) && pong_awdl_may(5220) && pong_awdl_may(5745) && !pong_awdl_may(5260) && !pong_awdl_may(5825 + 20), "channels"); char c[3]; pong_awdl_country(c); CHECK(c[0] == 'Z' && c[1] == 'Z', "country %s", c);
  const u16 list[16] = { 5220, 0, 5745, 0, 5220, 0, 0, 0, 2437, 0, 5745, 0, 0, 5220 }; CHECK(!pong_awdl_set_chanseq(list, 16) && !pong_awdl_configure(1, 1, self), "settings"); run(300); CHECK(vdevs == 1 && fw.made == 1, "one interface"); zero(); run(20000);
  CHECK(fw.scans && fw.seen[0] && fw.psf && fw.mif, "visits %u, on 6: %u, psf %u, mif %u", fw.scans, fw.seen[0], fw.psf, fw.mif); CHECK(!fw.seen[3], "another channel"); CHECK(!count(AwdlSendErrors) && !count(AwdlVisitErrors), "errors"); printf("  no link, no neighbour: %u visits, %llu%% of the time, %u psf, %u mif in 20 s\n", fw.scans, fw.away / 200000, fw.psf, fw.mif); }
static unsigned share(const char *what, unsigned rate) { run(2000); zero(); for (int i = 0; i < 200; i++) { frames += rate / 10; run(100); } const unsigned s = fw.away / 200000; printf("  %s: %u visits, %u%% of the time away, %u turns a second\n", what, fw.scans, s, turns / 20); return s; }
static void station_first(void) { part = "station first"; air = 1; const unsigned a = share("linked, no traffic", 0), b = share("linked, 200 frames a second", 200), c = share("linked, 20000 frames a second", 20000); CHECK(a <= 35 && b <= a && c <= b && c <= 10, "%u %u %u%%", a, b, c);
  /* a scan and a join: the radio is free at once, and stays so */
  for (int join = 0; join < 2; join++) for (int i = 0; i < 30; i++) { unsigned guard = 0; while (!away() && guard++ < 5000) run(1); CHECK(away(), "a visit"); run(i % 9); nw_wifi_awdl_yield(join); CHECK(!away() && ar->scan.state == ATH11K_SCAN_IDLE, "the radio is not free: %d", ar->scan.state); CHECK(!join || !vdevs, "a join beside the second interface");
    air = join ? 4 : 3; zero(); run(1500); CHECK(!fw.scans && !fw.psf && !fw.mif, "%u visits during a %s", fw.scans, join ? "join" : "scan"); air = 1; run(700); }
  CHECK(count(AwdlYields) == 60, "counted"); run(3000); CHECK(vdevs == 1, "back"); }

/* ---- the neighbour ---- */
static struct hal_rx_desc *data_frame(u8 *room, const u8 *to, const u8 *bssid, int form, const char *text, unsigned flaws) {
  struct hal_rx_desc *d = (void *)room; struct hal_rx_desc_wcn6855 *w = &d->u.wcn6855; u8 *b = room + sizeof *d + 2, llc[] = { 0xaa, 0xaa, 3, 0, 0x17, 0xf2, 8, 0, 3, 4, 1, 0, 0, 0, 0x86, 0xdd }; memset(room, 0, DP_RX_BUFFER_SIZE); size_t n = 0, t = strlen(text) + 1;
  u8 h[26] = { 0x88, 0 }; memcpy(h + 4, to, 6); memcpy(h + 10, other, 6); memcpy(h + 16, bssid, 6); h[22] = 0x50; memcpy(w->hdr_status, h, 26);
  if (form == DP_RX_DECAP_TYPE_8023) { memcpy(b, to, 6); memcpy(b + 6, other, 6); b[12] = (sizeof llc + t) >> 8; b[13] = sizeof llc + t; n = 14; if (flaws & 8) b[12] = 8; } else { memcpy(b, h, 26); n = 26; if (form == DP_RX_DECAP_TYPE_NATIVE_WIFI) { b[0] = 8; n = 24; } }
  memcpy(b + n, llc, sizeof llc); n += sizeof llc; memcpy(b + n, text, t); n += t; if (form == DP_RX_DECAP_TYPE_RAW) n += 4; if (flaws & 4) n = 5;
  w->msdu_end.info2 = cpu_to_le32(RX_MSDU_END_INFO2_FIRST_MSDU_WCN6855 | FIELD_PREP(RX_MSDU_END_INFO2_L3_HDR_PADDING, 2)); w->msdu_start.info1 = cpu_to_le32(FIELD_PREP(RX_MSDU_START_INFO1_MSDU_LENGTH, n)); w->msdu_start.info2 = cpu_to_le32(FIELD_PREP(RX_MSDU_START_INFO2_DECAP_FORMAT, form));
  w->attention.info2 = cpu_to_le32(flaws & 1 ? 0 : RX_ATTENTION_INFO2_MSDU_DONE); w->attention.info1 = cpu_to_le32(flaws & 2 ? RX_ATTENTION_INFO1_FCS_ERR : 0); w->msdu_start.phy_meta_data = cpu_to_le32(5220 << 16 | 44); return d; }
static int one_left(int id, void *p, void *c) { return 1; }
static void peers(void) { part = "peer"; static u8 room[DP_RX_BUFFER_SIZE + 64] __aligned(8); CHECK(!nw_awdl_proto_init(&peer, other, us / 1000), "peer"); nw_awdl_proto_set_enabled(&peer, true, 1, us / 1000); near = true; air = 1; frames = 0; run(6000);
  struct nw_wifi_awdl_status s = state(); CHECK(s.peer_count == 1 && s.rx_psf && s.rx_mif, "peers %u, psf %u, mif %u", s.peer_count, s.rx_psf, s.rx_mif);
  /* its data, in each form and from each way out of the receive hardware */
  for (int form = 0; form < 4; form++) for (int way = 0; way < 4; way++) { if (form == DP_RX_DECAP_TYPE_ETHERNET2_DIX) continue; const u32 before = count(way), was = given; char text[40]; scnprintf(text, sizeof text, "payload %d %d", form, way);
    struct hal_rx_desc *d = data_frame(room, self, bss, form, text, 0); ((struct hal_rx_desc_wcn6855 *)d)->hdr_status[22] = 0x10 * (form * 4 + way + 1); if (form != DP_RX_DECAP_TYPE_8023) room[sizeof *d + 2 + 22] = 0x10 * (form * 4 + way + 1);
    CHECK(pong_awdl_take(ar, d, way), "form %d way %d", form, way); run(60); CHECK(given == was + 1 && count(way) == before + 1, "form %d way %d: given %u", form, way, given - was);
    CHECK(!memcmp(last_eth, self, 6) && !memcmp(last_eth + 6, other, 6) && last_eth[12] == 0x86 && last_eth[13] == 0xdd && last_len >= 14 + strlen(text) && !memcmp(last_eth + 14, text, strlen(text)), "as Ethernet"); }
  const u32 was = given; static const u8 ap[6] = { 2, 7, 7, 7, 7, 7 }; CHECK(!pong_awdl_take(ar, data_frame(room, self, ap, DP_RX_DECAP_TYPE_8023, "x", 0), 0), "the station's own frames are not ours");
  for (unsigned f = 1; f < 16; f <<= 1) CHECK(!pong_awdl_take(ar, data_frame(room, self, bss, DP_RX_DECAP_TYPE_8023, "x", f), 1), "damaged %u", f);
  for (int i = 0; i < 200000; i++) { struct hal_rx_desc *d = data_frame(room, self, bss, arc4random() & 3, "random", 0); for (int k = arc4random() % 6; k >= 0; k--) ((u32 *)room)[arc4random() % ((sizeof *d + 80) / 4)] = arc4random(); memcpy(d->u.wcn6855.hdr_status + 16, bss, 6); pong_awdl_take(ar, d, i & 3); } run(2000); CHECK(given >= was, "random");
  /* our data to it: on its channels only, unicast by the data command */
  u8 eth[200] = { 0 }; memcpy(eth, other, 6); memcpy(eth + 6, self, 6); eth[12] = 0x86; eth[13] = 0xdd; zero(); for (int i = 0; i < 40; i++) { eth[60] = i; memcpy(eth, i & 1 ? (const u8[]){ 0x33, 0x33, 0, 0, 0, 1 } : other, 6); CHECK(!pong_awdl_tx(eth, sizeof eth), "queue"); run(50); } run(4000);
  CHECK(fw.data >= 40 && fw.tagged >= 20 && fw.multicast >= 20, "sent %u, %u by the data command, %u to all", fw.data, fw.tagged, fw.multicast); CHECK(!idr_for_each(&ar->txmgmt_idr, one_left, NULL) && !atomic_read(&ar->num_pending_mgmt_tx), "frames that never came back"); struct nw_awdl_ua_stats u; nw_awdl_bridge_ua_stats_get(&u); CHECK(u.txc[NW_AWDL_TXC_UC_DATA][NW_AWDL_TXC_OK] == u.txd_uc && u.txd_uc >= 20 && u.txc[NW_AWDL_TXC_GROUP][NW_AWDL_TXC_OK] >= 20, "the bridge heard of %u of %u", u.txc[0][0], u.txd_uc); unsigned full = 0; for (int i = 0; i < 1000; i++) full += pong_awdl_tx(eth, sizeof eth) != 0; CHECK(full == 1000 - 128, "the queue holds %u", 1000 - full); run(3000); }

static void sleeps(void) { part = "rest"; for (int i = 0; i < 25; i++) { run(200 + i * 7); may = false; pong_awdl_turn(false); CHECK(!vdevs && !away() && ar->scan.state == ATH11K_SCAN_IDLE, "round %d: the radio cannot rest", i); quiet("resting"); CHECK(turns <= 12, "%u turns in 3 s of rest", turns); u8 e[60] = { 0 }; CHECK(pong_awdl_tx(e, 60), "kept for later"); may = true; run(1500); CHECK(vdevs == 1 && state().enabled, "back"); }
  zero(); run(5000); CHECK(fw.scans && fw.psf && state().peer_count == 1, "alive again");
  part = "off again"; CHECK(!pong_awdl_set(0) && !powered, "off"); run(50); quiet("off"); CHECK(!nw_awdl_bridge_is_active() && pong_awdl_wait(300) == 300, "off"); CHECK(!pong_awdl_set(1) && powered == 1 && started == 1 && ports == 1, "on again, the same interface"); CHECK(!pong_awdl_configure(1, 1, self), "macOS"); run(3000); CHECK(vdevs == 1 && fw.scans, "on again"); }
/* A new start of the firmware: Linux's variables are as at boot (here: what Awdl.c and the bridge keep is ended), Awdl.cpp's stay */
static void restarts(void) { part = "restart"; may = false; pong_awdl_turn(false); nw_wifi_awdl_end(); may = true; zero(); run(4000); CHECK(vdevs == 1 && fw.made == 1 && fw.scans && fw.seen[0] && fw.seen[3] == 0 && state().enabled, "the settings are given again"); }
static void law_changes(void) { part = "law"; rules_are(0, NL80211_RRF_NO_IR); run(2000); zero(); run(8000); CHECK(!pong_awdl_may(5220) && !pong_awdl_may(5745) && pong_awdl_may(2437), "channels"); CHECK(fw.seen[0] && !fw.seen[1] && !fw.seen[2] && count(AwdlNotAllowed), "only channel 6"); rules_are(NL80211_RRF_NO_IR, NL80211_RRF_NO_IR); run(200); zero(); run(3000); CHECK(!fw.scans && !fw.psf, "nowhere"); rules_are(0, 0); run(3000); }
/* The two tests without Apple's daemon */
static void alone(void) { part = "alone"; for (int i = 0; i < 2; i++) { CHECK(!pong_awdl_set(0), "off"); quiet("off"); CHECK(!pong_awdl_set(2), "listens"); run(1000); zero(); const u32 heard = state().rx_psf; run(6000);
    CHECK(vdevs == 1 && fw.scans && !fw.psf && !fw.mif && !fw.data && count(AwdlHeld), "listening only: %u visits, %u psf", fw.scans, fw.psf); CHECK(state().rx_psf > heard, "but it hears"); if (i) { CHECK(!pong_awdl_set(3), "sends"); run(1000); zero(); run(4000); CHECK(fw.psf && fw.mif, "and sends"); } }
  CHECK(!pong_awdl_set(1), "on"); run(500); CHECK(!state().enabled, "now it is the daemon's"); CHECK(!pong_awdl_configure(1, 1, self), "macOS"); run(3000); CHECK(fw.psf, "on"); }
static void trouble(void) { part = "trouble"; for (int m = Mute; m < Short; m++) { mood = m; const u64 from = us; zero(); run(3000); printf("  %s: %u visits asked in %llu ms\n", m == Mute ? "no answers" : m == NoArrival ? "never arrives" : "start fails", fw.scans, (us - from) / 1000); CHECK(!fw.psf && !fw.mif && !fw.data, "sent without a channel"); CHECK(fw.scans <= 14, "%u visits asked", fw.scans); mood = Fine; run(6000); zero(); run(4000); CHECK(fw.scans && fw.psf, "well again after %d", m); }
  /* the firmware ends visits early: nothing is sent after that, and nobody waits for the rest */
  mood = Short; run(1000); zero(); const u32 late = count(AwdlLate); run(6000); CHECK(fw.scans && count(AwdlLate) == late, "%u frames after the visit", count(AwdlLate) - late); mood = Fine; run(1000);
  while (away() || ar->scan.state != ATH11K_SCAN_IDLE) run(1);
  static const u8 frame[30] = { 0xd0 }; struct cfg80211_mgmt_tx_params p = { .chan = &five[2], .buf = frame, .len = sizeof frame }; u64 c; zero(); CHECK(pong_awdl_send(&p, &c) == -EAGAIN && count(AwdlLate) == late + 1, "sent without a visit"); pong_awdl_flush(); CHECK(!fw.commands, "sent");
  latency = 30; zero(); run(5000); CHECK(fw.scans && fw.psf, "a slow radio"); latency = 4; }
static void silence(void) { part = "messages"; char t[1024]; CHECK(pong_awdl_text(t, sizeof t) > 200 && strlen(t) < 1000, "%zu", strlen(t)); printf("%s\n", t); static const char *hidden[] = { "02:01:01", "02:09:09", "0201010101", "0209090909", "00:25:00", "secret-service", "ZZ" };
  for (unsigned i = 0; i < ARRAY_SIZE(hidden); i++) CHECK(!strstr(said, hidden[i]) && !strstr(t, hidden[i]), "%s in the log", hidden[i]); CHECK(said_n, "nothing said at all"); }
int main(void) { lx_plat = &plat; lx_root_init(); radio_up(); off(); idle(); station_first(); peers(); u8 name[] = { 0x10, 17, 0, 3, 14, 's', 'e', 'c', 'r', 'e', 't', '-', 's', 'e', 'r', 'v', 'i', 'c', 'e', 0 }; pong_awdl_set_service_tlvs(name, sizeof name); sleeps(); restarts(); law_changes(); alone(); trouble(); silence(); printf("PASS awdl\n"); return 0; }
