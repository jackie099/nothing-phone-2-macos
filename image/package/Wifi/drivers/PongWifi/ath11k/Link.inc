/* A firmware miss is a hint. Only this peer's beacons or validated
 * data can cancel it. A train of unacknowledged TX completions can also
 * detect a disappeared AP when the firmware does not send a miss. */
/* A restarted AP may return with the same BSSID before the miss timer
 * expires. Two consecutive beacons on a clock more than a second behind
 * its previous TSF indicate that the old association is no longer usable. */
static void peer_beacon(const u8 *timestamp) {
  u64 tsf=0;
  for (int i=7;i>=0;--i) tsf=(tsf<<8)|timestamp[i];
  if (!tsf) return;
  if (C.peer_tsf>tsf && C.peer_tsf-tsf>1000000) {
    if (++C.rewound>=2) teardown(1,0);
    return;
  }
  C.rewound=0;
  if (tsf>C.peer_tsf) C.peer_tsf=tsf;
  peer_frames++;
}
void nw_sta_link_lost(void) {
  if (C.state == NW_STA_UP) {
    if (!C.bmiss_at) {
      C.bmiss_at = lx_now_ms();
      C.bmiss_frames = peer_frames;
    }
  } else if (C.state >= NW_STA_AUTH) connect_done(NW_RES_REJECTED);
}
/* Watch.h: nothing comes back. Reason 4, inactivity. */
void nw_wifi_let_go(void) {
  if (C.state == NW_STA_UP) teardown(1, 4);
}
static void beacon_miss_check(u64 now) {
  if (C.acked != nw_wifi_data_acked) {
    C.acked = nw_wifi_data_acked;
    C.unacked = nw_wifi_data_unacked;
  }
  bool no_ack=nw_wifi_data_unacked-C.unacked>=8;
  if (!C.bmiss_at && no_ack) nw_sta_link_lost();
  if (!C.bmiss_at) return;
  if (!no_ack && peer_frames-C.bmiss_frames >= 2) {
    C.bmiss_at = 0;
    C.unacked = nw_wifi_data_unacked;
  } else if (now >= C.bmiss_at + 5000) {
    lx_log(4, "wifi: peer silent after loss indication");
    teardown(1, 0);
  }
}
