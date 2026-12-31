/* What an access point asks of its stations: how soon and how long each kind of traffic may send (WMM), and in 2.4 GHz whether the oldest
 * devices have to be warned before a frame (ERP). Told to the radio on a join and when a beacon changes it, as Linux does:
 * _ieee80211_sta_wmm_params(), ieee80211_set_wmm_default(), ieee80211_handle_bss_capability(). */
static struct { int count, together; u8 closed; unsigned sent[4]; } rules;   /* closed: kinds that only send after asking, a bit each; we never ask */
static const u8 *wmm_of(const u8 *ie, unsigned len) {
  const struct element *e;
  for_each_element_id(e, WLAN_EID_VENDOR_SPECIFIC, ie, len)
    if (e->datalen >= 24 && !memcmp(e->data, "\0\x50\xf2\2\1\1", 6)) return e->data;   /* the parameters, version 1 */
  return 0;
}
static const u8 *mu_of(const u8 *ie, unsigned len) {
  const struct element *e; static const u8 kind = WLAN_EID_EXT_HE_MU_EDCA;
  if (!g_vif->bss_conf.he_support) return 0;
  e = cfg80211_find_elem_match(WLAN_EID_EXTENSION, ie, len, &kind, 1, 0);
  return e && e->datalen >= 14 ? e->data + 1 : 0;
}
/* Without WMM there is one kind of traffic: our packets have to be the old ones then. A network with 802.11n always has it. */
static bool has_kinds(void) { return wmm_of(C.ap.ie, C.ap.ie_len) || find_ie(C.ap.ie, C.ap.ie_len, WLAN_EID_HT_CAPABILITY); }
static void tell_kinds(const u8 *wmm, const u8 *mu) {   /* mu: the ones for a radio that the access point calls up itself, Wi-Fi 6 only */
  static const u8 kinds[4] = { IEEE80211_AC_BE, IEEE80211_AC_BK, IEEE80211_AC_VI, IEEE80211_AC_VO };   /* as the element numbers them */
  struct ieee80211_tx_queue_params q[4]; unsigned seen = 0; u8 closed = 0;
  if (rules.count == (wmm ? wmm[6] & 15 : -1) && rules.together == (mu ? mu[0] & 15 : -1)) return;   /* told already */
  memset(q, 0, sizeof q);
  for (int i = 0; wmm && i < 4; i++) {
    const u8 *r = wmm + 8 + 4 * i, ac = kinds[r[0] >> 5 & 3];
    q[ac].aifs = max(r[0] & 15, 2); q[ac].acm = r[0] >> 4 & 1; q[ac].txop = r[2] | r[3] << 8;
    q[ac].cw_min = (1u << (r[1] & 15)) - 1; q[ac].cw_max = (1u << (r[1] >> 4)) - 1;
    if (q[ac].cw_min && q[ac].cw_min <= q[ac].cw_max) seen |= 1u << ac;
    closed |= q[ac].acm << ac;
  }
  if (wmm && seen != 15) lx_log(4, "wifi: the access point's rules make no sense, the general ones instead");
  if (seen != 15) { closed = 0; for (int ac = 0; ac < 4; ac++) q[ac] = (struct ieee80211_tx_queue_params){ .aifs = 2, .cw_min = 15, .cw_max = 1023 }; }
  for (int i = 0; mu && i < 4; i++) { q[kinds[i]].mu_edca = true; memcpy(&q[kinds[i]].mu_edca_param_rec, mu + 1 + 3 * i, 3); }
  rules.count = wmm ? wmm[6] & 15 : -1; rules.together = mu ? mu[0] & 15 : -1; rules.closed = closed;
  for (int ac = 0; g_ops->conf_tx && ac < 4; ac++) {
    int r = g_ops->conf_tx(g_hw, g_vif, 0, ac, &q[ac]);
    if (r) lx_log(4, "wifi: rules for kind %d refused: %d", ac, r);
  }
  lx_log(6, "wifi: rules %d, wait/least/most/time: voice %u/%u/%u/%u video %u/%u/%u/%u normal %u/%u/%u/%u background %u/%u/%u/%u, only on request %x", rules.count,
    q[0].aifs, q[0].cw_min, q[0].cw_max, q[0].txop, q[1].aifs, q[1].cw_min, q[1].cw_max, q[1].txop, q[2].aifs, q[2].cw_min, q[2].cw_max, q[2].txop,
    q[3].aifs, q[3].cw_min, q[3].cw_max, q[3].txop, closed);
}
/* The changes to tell the driver. */
static u64 old_devices(u16 caps, const u8 *ie, unsigned len) {
  struct ieee80211_bss_conf *b = &g_vif->bss_conf; const u8 *erp = find_ie(ie, len, WLAN_EID_ERP_INFO); u64 changed = 0;
  if (erp && !erp[1]) erp = 0;
  const bool warn = erp && erp[2] & WLAN_ERP_USE_PROTECTION, quick = erp ? !(erp[2] & WLAN_ERP_BARKER_PREAMBLE) : !!(caps & WLAN_CAPABILITY_SHORT_PREAMBLE),
    slot = C.ap.freq >= 4900 || caps & WLAN_CAPABILITY_SHORT_SLOT_TIME;
  if (b->use_cts_prot != warn) changed |= BSS_CHANGED_ERP_CTS_PROT;
  if (b->use_short_preamble != quick) changed |= BSS_CHANGED_ERP_PREAMBLE;
  if (b->use_short_slot != slot) changed |= BSS_CHANGED_ERP_SLOT;
  b->use_cts_prot = warn; b->use_short_preamble = quick; b->use_short_slot = slot;
  return changed;
}
/* Before the first frame of a join: nothing of the network before. */
static void rules_begin(void) { rules.closed = 0; rules.count = -2; if (nw_wifi_fix & 32) tell_kinds(0, 0); }
/* Associated. The radio may still know the network before, so it hears all three. */
static u64 rules_join(void) {
  tell_kinds(wmm_of(C.ap.ie, C.ap.ie_len), mu_of(C.ap.ie, C.ap.ie_len)); old_devices(C.ap.caps, C.ap.ie, C.ap.ie_len);
  return BSS_CHANGED_ERP_CTS_PROT | BSS_CHANGED_ERP_PREAMBLE | BSS_CHANGED_ERP_SLOT;
}
/* A beacon of our access point, from the time stamp on. */
static void rules_beacon(const u8 *b, unsigned len) {
  if (len < 12 || !(nw_wifi_fix & 32)) return;
  const u8 *wmm = wmm_of(b + 12, len - 12); u64 changed = old_devices(b[10] | b[11] << 8, b + 12, len - 12);
  if (wmm) tell_kinds(wmm, mu_of(b + 12, len - 12));
  if (changed) { lx_log(6, "wifi: old devices: warn %d, short start %d, short slot %d", g_vif->bss_conf.use_cts_prot, g_vif->bss_conf.use_short_preamble, g_vif->bss_conf.use_short_slot);
    g_ops->link_info_changed(g_hw, g_vif, &g_vif->bss_conf, changed); }
}
/* The kind of the next nw_wifi_tx(): 0 normal, 1 background, 2 video, 3 voice, as macOS counts (mbuf_traffic_class_t). */
static unsigned next_kind;
void nw_wifi_kind(unsigned kind) { next_kind = kind; }
/* The number it goes out with. A kind that is only for those who asked goes one lower, as ieee80211_downgrade_queue(). */
static u8 number_of(void) {
  static const u8 number[4] = { 0, 1, 5, 6 }, ac[4] = { IEEE80211_AC_BE, IEEE80211_AC_BK, IEEE80211_AC_VI, IEEE80211_AC_VO }, lower[4] = { 1, 1, 0, 2 };
  unsigned kind = next_kind; next_kind = 0;
  if (kind > 3 || !C.kinds || !(nw_wifi_fix & 32)) kind = 0;
  while (rules.closed >> ac[kind] & 1 && lower[kind] != kind) kind = lower[kind];
  rules.sent[kind]++;   /* nw_wifi_join_text() */
  return number[kind];
}
