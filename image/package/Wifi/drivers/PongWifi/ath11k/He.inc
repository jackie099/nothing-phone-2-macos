/* Wi-Fi 6 (802.11ax, "HE"): both sides name their abilities in the join, the driver tells the firmware what they have in common, and the
 * firmware does the rest. As Linux: ieee80211_verify_{sta,peer}_he_mcs_support(), ieee80211_put_he_cap(), ieee80211_he_cap_ie_to_sta_he_cap()
 * and the HE part of ieee80211_assoc_config_link(). */
static struct { const struct ieee80211_sta_he_cap *own; const struct ieee80211_he_cap_elem *ap; const struct ieee80211_he_operation *net; } he;   /* ap, net: in C.ap.ie */
static const u8 *more_of(u8 kind, unsigned least, const u8 *ie, unsigned len) {   /* an element of the later kinds, without its two numbers */
  const struct element *e = cfg80211_find_elem_match(WLAN_EID_EXTENSION, ie, len, &kind, 1, 0);
  return e && e->datalen >= 1 + least ? e->data + 1 : 0;
}
/* Two bits for each number of streams: 0 steps to 7, 1 to 9, 2 to 11, 3 none. */
static bool he_enough(__le16 has, u16 asked) {
  for (int s = 0; s < 16; s += 2) { const unsigned h = le16_to_cpu(has) >> s & 3, a = asked >> s & 3; if (a != 3 && (h == 3 || h < a)) return false; }
  return true;
}
static __le16 he_both(__le16 a, __le16 b) {
  unsigned r = 0;
  for (int s = 0; s < 16; s += 2) { const unsigned x = le16_to_cpu(a) >> s & 3, y = le16_to_cpu(b) >> s & 3; r |= (x == 3 || y == 3 ? 3 : min(x, y)) << s; }
  return cpu_to_le16(r);
}
/* Before the first frame of a join, after the abilities of 802.11n and ac. */
static void he_begin(void) {
  struct ieee80211_bss_conf *b = &g_vif->bss_conf; const u8 *ie = C.ap.ie; const unsigned len = C.ap.ie_len; const bool five = C.ap.freq >= 4900;
  const struct ieee80211_supported_band *sb = g_hw->wiphy->bands[g_cap_band];
  memset(&he, 0, sizeof he); b->he_support = false; memset(&b->he_oper, 0, sizeof b->he_oper); memset(&b->he_bss_color, 0, sizeof b->he_bss_color);
  const struct ieee80211_sta_he_cap *own = sb && nw_wifi_fix & 64 && C.ap.freq < 5925 ? ieee80211_get_he_iftype_cap_vif(sb, g_vif) : 0;
  if (!own || !g_ht_on || !find_ie(ie, len, WLAN_EID_HT_CAPABILITY) || !wmm_of(ie, len) || (five && (!g_vht_on || !find_ie(ie, len, WLAN_EID_VHT_CAPABILITY)))) return;
  const u8 *cap = more_of(WLAN_EID_EXT_HE_CAPABILITY, sizeof *he.ap + 4, ie, len), *net = more_of(WLAN_EID_EXT_HE_OPERATION, sizeof *he.net, ie, len);
  if (!cap || !net) return;
  const struct ieee80211_he_cap_elem *ap = (const void *)cap; const struct ieee80211_he_operation *op = (const void *)net;
  const unsigned room = ie + len - cap, end = cap[-2] - 1, maps = sizeof *ap + ieee80211_he_mcs_nss_size(ap);   /* cap[-2]: the length, with the number of the kind */
  if (end > room || end < maps || (ap->phy_cap_info[6] & IEEE80211_HE_PHY_CAP6_PPE_THRESHOLD_PRESENT && (end == maps || end < maps + ieee80211_he_ppe_size(cap[maps], ap->phy_cap_info)))) return;
  const struct ieee80211_he_mcs_nss_supp *has = (const void *)(ap + 1); const u16 asked = le16_to_cpu(op->he_mcs_nss_set);
  /* One stream is a must. What the network asks of everybody has to be possible for it and for us; all zeroes is a known mistake of telephones. */
  if (!he_enough(has->rx_mcs_80, 0xfffc) || !he_enough(has->tx_mcs_80, 0xfffc) || (asked && !(he_enough(has->rx_mcs_80, asked) && he_enough(has->tx_mcs_80, asked) &&
      he_enough(own->he_mcs_nss_supp.rx_mcs_80, asked) && he_enough(own->he_mcs_nss_supp.tx_mcs_80, asked)))) { lx_log(4, "wifi: its Wi-Fi 6 makes no sense or is not for us, without it"); return; }
  const u32 p = le32_to_cpu(op->he_oper_params);
  he.own = own; he.ap = ap; he.net = op; b->he_support = true; b->he_oper.params = p; b->he_oper.nss_set = asked;
  b->he_bss_color.color = u32_get_bits(p, IEEE80211_HE_OPERATION_BSS_COLOR_MASK); b->he_bss_color.partial = !!(p & IEEE80211_HE_OPERATION_PARTIAL_BSS_COLOR);
  b->he_bss_color.enabled = !(p & IEEE80211_HE_OPERATION_BSS_COLOR_DISABLED);
  b->htc_trig_based_pkt_ext = u32_get_bits(p, IEEE80211_HE_OPERATION_DFLT_PE_DURATION_MASK); b->frame_time_rts_th = u32_get_bits(p, IEEE80211_HE_OPERATION_RTS_THRESHOLD_MASK);
}
/* Our abilities, at the width of this network. */
static void he_say(struct sk_buff *skb) {
  if (!he.own) return;
  struct ieee80211_he_cap_elem e = he.own->he_cap_elem; const bool wide = g_width == NL80211_CHAN_WIDTH_160;
  const u8 most = wide ? IEEE80211_HE_PHY_CAP8_DCM_MAX_RU_2x996 : g_width == NL80211_CHAN_WIDTH_80 ? IEEE80211_HE_PHY_CAP8_DCM_MAX_RU_996 :
    g_width == NL80211_CHAN_WIDTH_40 ? IEEE80211_HE_PHY_CAP8_DCM_MAX_RU_484 : IEEE80211_HE_PHY_CAP8_DCM_MAX_RU_242, ru = e.phy_cap_info[8] & IEEE80211_HE_PHY_CAP8_DCM_MAX_RU_MASK;
  e.phy_cap_info[8] = (e.phy_cap_info[8] & ~IEEE80211_HE_PHY_CAP8_DCM_MAX_RU_MASK) | min(ru, most);
  if (!wide) {
    e.phy_cap_info[0] &= ~(IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_160MHZ_IN_5G | IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_80PLUS80_MHZ_IN_5G);
    e.phy_cap_info[5] &= ~IEEE80211_HE_PHY_CAP5_BEAMFORMEE_NUM_SND_DIM_ABOVE_80MHZ_MASK;
    e.phy_cap_info[7] &= ~(IEEE80211_HE_PHY_CAP7_STBC_TX_ABOVE_80MHZ | IEEE80211_HE_PHY_CAP7_STBC_RX_ABOVE_80MHZ);
    if (g_width != NL80211_CHAN_WIDTH_80 && g_width != NL80211_CHAN_WIDTH_40) {
      e.phy_cap_info[0] &= ~(IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_40MHZ_80MHZ_IN_5G | IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_40MHZ_IN_2G);
      e.phy_cap_info[9] &= ~IEEE80211_HE_PHY_CAP9_LONGER_THAN_16_SIGB_OFDM_SYM; }
  }
  const unsigned maps = ieee80211_he_mcs_nss_size(&e), ppe = ieee80211_he_ppe_size(he.own->ppe_thres[0], e.phy_cap_info);
  const u8 head[] = { WLAN_EID_EXTENSION, 1 + sizeof e + maps + ppe, WLAN_EID_EXT_HE_CAPABILITY };
  skb_put_data(skb, head, sizeof head); skb_put_data(skb, &e, sizeof e); skb_put_data(skb, &he.own->he_mcs_nss_supp, maps); skb_put_data(skb, he.own->ppe_thres, ppe);
}
/* What it can do of what we can. Its streams, 0 without Wi-Fi 6. */
static int he_peer(struct ieee80211_sta *sta) {
  struct ieee80211_sta_he_cap *h = &sta->deflink.he_cap; struct ieee80211_he_mcs_nss_supp *m = &h->he_mcs_nss_supp; int streams = 0;
  memset(h, 0, sizeof *h);
  if (!he.own) return 0;
  const struct ieee80211_he_mcs_nss_supp *o = &he.own->he_mcs_nss_supp; const u8 *maps = (const u8 *)(he.ap + 1); const unsigned n = ieee80211_he_mcs_nss_size(he.ap);
  h->has_he = true; h->he_cap_elem = *he.ap; memset(m, 0xff, sizeof *m); memcpy(m, maps, n);
  if (h->he_cap_elem.phy_cap_info[6] & IEEE80211_HE_PHY_CAP6_PPE_THRESHOLD_PRESENT) memcpy(h->ppe_thres, maps + n, min_t(unsigned, ieee80211_he_ppe_size(maps[n], he.ap->phy_cap_info), sizeof h->ppe_thres));
  m->rx_mcs_80 = he_both(m->rx_mcs_80, o->tx_mcs_80); m->tx_mcs_80 = he_both(m->tx_mcs_80, o->rx_mcs_80);
  if (g_width == NL80211_CHAN_WIDTH_160 && he.ap->phy_cap_info[0] & he.own->he_cap_elem.phy_cap_info[0] & IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_160MHZ_IN_5G) {
    m->rx_mcs_160 = he_both(m->rx_mcs_160, o->tx_mcs_160); m->tx_mcs_160 = he_both(m->tx_mcs_160, o->rx_mcs_160); }
  else { m->rx_mcs_160 = m->tx_mcs_160 = cpu_to_le16(0xffff); h->he_cap_elem.phy_cap_info[0] &= ~IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_160MHZ_IN_5G; }
  m->rx_mcs_80p80 = m->tx_mcs_80p80 = cpu_to_le16(0xffff); h->he_cap_elem.phy_cap_info[0] &= ~IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_80PLUS80_MHZ_IN_5G;
  for (int s = 0; s < 8; s++) if ((le16_to_cpu(m->rx_mcs_80) >> 2 * s & 3) != 3) streams = s + 1;
  return streams;
}
/* The answer to our join, before the driver hears of it: what the driver has to be told of Wi-Fi 6. It may have refused it to us. */
static u64 he_join(const u8 *ie, unsigned len) {
  if (he.own && !more_of(WLAN_EID_EXT_HE_CAPABILITY, sizeof *he.ap + 4, ie, len)) {
    he.own = 0; g_vif->bss_conf.he_support = false; memset(&C.sta->deflink.he_cap, 0, sizeof C.sta->deflink.he_cap); }
  return he.own && g_vif->bss_conf.he_bss_color.enabled ? BSS_CHANGED_HE_BSS_COLOR : 0;
}
