/* kern.pong_awdl: neighbours' frames. Nobody here is associated with their senders, so the radio returns them as errors, or with
 * the wrong header: the station's data arrive as Ethernet, and that has no room for AWDL's network address. The descriptor in front
 * of the payload still has the frame's own header. `way`: 0 as good frames, 1 to 3 the three rings of the refused ones. */
int nw_awdl_bridge_is_active(void);
int nw_awdl_is_action_frame(const u8 *, size_t);
int nw_awdl_mgmt_rx_hook(const u8 *, size_t, u32, s8, u64);
int nw_awdl_is_data_frame(const u8 *, size_t);
int nw_awdl_data_rx_hook(const u8 *, size_t, u32, s8);
u64 PongWifiNs(void);
unsigned pong_awdl_ways[4], pong_awdl_decaps[4], pong_awdl_any[4];
/* The frame as it was in the air, without its checksum, into `out`. 0: not AWDL's, or damaged. */
static size_t pong_awdl_frame(struct ath11k_base *ab, struct hal_rx_desc *desc, u8 *out, size_t room)
{
	static const u8 bssid[ETH_ALEN] = { 0x00, 0x25, 0x00, 0xff, 0x94, 0x73 };
	const struct ieee80211_hdr *hdr = (const void *)ath11k_dp_rx_h_80211_hdr(ab, desc);
	struct rx_attention *seen = ath11k_dp_rx_get_attention(ab, desc);
	const size_t at = ab->hw_params.hal_desc_sz + ath11k_dp_rx_h_msdu_end_l3pad(ab, desc);
	size_t len = ath11k_dp_rx_h_msdu_start_msdu_len(ab, desc), own;
	const u8 *body = (const u8 *)desc + at;
	const u8 decap = ath11k_dp_rx_h_msdu_start_decap_type(ab, desc);

	if (!ether_addr_equal(hdr->addr3, bssid) || (hdr->frame_control & cpu_to_le16(IEEE80211_FCTL_TODS | IEEE80211_FCTL_FROMDS | IEEE80211_FCTL_PROTECTED)))
		return 0;
	if (!ath11k_dp_rx_h_attn_msdu_done(seen) || (ath11k_dp_rx_h_attn_mpdu_err(seen) & (DP_RX_MPDU_ERR_FCS | DP_RX_MPDU_ERR_OVERFLOW | DP_RX_MPDU_ERR_MPDU_LEN)) ||
	    !ath11k_dp_rx_h_msdu_end_first_msdu(ab, desc) || len < ETH_HLEN || at + len > DP_RX_BUFFER_SIZE)
		return 0;
	if (decap < ARRAY_SIZE(pong_awdl_decaps)) pong_awdl_decaps[decap]++;
	if (decap == DP_RX_DECAP_TYPE_RAW || decap == DP_RX_DECAP_TYPE_NATIVE_WIFI) {
		if (decap == DP_RX_DECAP_TYPE_RAW) len = len > FCS_LEN ? len - FCS_LEN : 0;
		if (len < sizeof(struct ieee80211_hdr_3addr) || len > room) return 0;
		memcpy(out, body, len);
		return len;
	}
	/* 802.3: a length, then the LLC header. A type instead of the length means another protocol than AWDL's. An aggregate's
	 * further packets have no header of their own and are not looked for: peers send none before an ADDBA answer. */
	own = sizeof(struct ieee80211_hdr_3addr);
	if ((body[12] << 8 | body[13]) >= 0x600 || own + len - ETH_HLEN > room) return 0;
	memcpy(out, hdr, own);
	out[0] &= ~IEEE80211_STYPE_QOS_DATA;      /* that part of the header is left out */
	memcpy(out + own, body + ETH_HLEN, len - ETH_HLEN);
	return own + len - ETH_HLEN;
}
static bool pong_awdl_take(struct ath11k *ar, struct hal_rx_desc *desc, unsigned way)
{
	static u8 frame[DP_RX_BUFFER_SIZE];
	struct ieee80211_rx_status st = {};
	size_t len;

	if (!nw_awdl_bridge_is_active()) return false;
	if (ar->scan.is_roc && ar->scan.state == ATH11K_SCAN_RUNNING) pong_awdl_any[way]++;
	if (!(len = pong_awdl_frame(ar->ab, desc, frame, sizeof(frame)))) return false;
	pong_awdl_ways[way]++;
	ath11k_dp_rx_h_ppdu(ar, desc, &st);
	/* The strength is not in the descriptor. -50 dBm as on ath12k: the senders' action frames bring the real one. */
	if (nw_awdl_is_action_frame(frame, len)) nw_awdl_mgmt_rx_hook(frame, len, st.freq, -50, PongWifiNs() / 1000);
	else if (nw_awdl_is_data_frame(frame, len)) nw_awdl_data_rx_hook(frame, len, st.freq, -50);
	return true;
}

