/* For us, or for everybody and not our own words again. In a network without a password there is neither a key nor a packet number. */
static int open_frame(const u8 *e){
  return !memcmp(e,g_vif->addr,6)||(is_multicast_ether_addr(e)&&memcmp(e+6,g_vif->addr,6));
}
void nw_sta_rx(struct sk_buff *skb){
  if(!g_vif)return;
  struct ieee80211_rx_status *st=IEEE80211_SKB_RXCB(skb);
  if(st->flag&(RX_FLAG_FAILED_FCS_CRC|RX_FLAG_MMIC_ERROR|RX_FLAG_ONLY_MONITOR))return;
  int decrypted=!!(st->flag&RX_FLAG_DECRYPTED);
  if(st->flag&RX_FLAG_8023){
    if(skb->len<14)return;
    nw_wifi_stats.frames++;J.data++;
    const u8 *e=skb->data;
    if(e[12]==0x88&&e[13]==0x8e){
      if(!memcmp(e,g_vif->addr,6)&&!memcmp(e+6,C.ap.bssid,6))
        handle_eapol(e+14,skb->len-14,decrypted);
    }else if(C.state==NW_STA_UP&&g_ev.rx&&(C.secure?decrypted&&(st->flag&RX_FLAG_PN_VALIDATED)&&!memcmp(e,g_vif->addr,6):
             !decrypted&&open_frame(e))){peer_frames++;g_ev.rx(e,skb->len);}
    else if(C.state==NW_STA_UP)ba_counts[BaUnusable]++;
    return;
  }
  if(skb->len<24)return;
  nw_wifi_stats.frames++;
  struct ieee80211_hdr *h=(void *)skb->data;
  if(ieee80211_is_beacon(h->frame_control)||ieee80211_is_probe_resp(h->frame_control)){
    nw_wifi_stats.beacons++;
    if(C.state<NW_STA_AUTH||g_scan_running)note_bss(skb);  /* a scan while connected clears the list as well: it has to fill it again */
    if(C.state==NW_STA_UP&&skb->len>=36&&ieee80211_is_beacon(h->frame_control)&&
            !memcmp(h->addr2,C.ap.bssid,6)&&!memcmp(h->addr3,C.ap.bssid,6))
     {peer_beacon(skb->data+24);rules_beacon(skb->data+24,skb->len-24);}
    return;
  }
  if(C.state<NW_STA_AUTH||memcmp(h->addr2,C.ap.bssid,6))return;
  int group=is_multicast_ether_addr(h->addr1);
  if(!group&&memcmp(h->addr1,g_vif->addr,6))return;
  if(ieee80211_is_mgmt(h->frame_control)){
    if(memcmp(h->addr3,C.ap.bssid,6)||(C.sta&&C.sta->mfp?!robust_in(skb,group,decrypted):group))return;
    if(skb->len>=26)on_mgmt(skb);
    return;
  }
  if(!ieee80211_is_data(h->frame_control)||(skb->data[1]&3)!=2)return;
  J.data++;
  unsigned hl=ieee80211_hdrlen(h->frame_control);
  if(hl>skb->len)return;
  int iv=ieee80211_has_protected(h->frame_control)&&!(st->flag&RX_FLAG_IV_STRIPPED);
  unsigned offset=hl+(iv?8:0);
  static const u8 pae[]={0xaa,0xaa,3,0,0,0,0x88,0x8e};
  if(!group&&!memcmp(h->addr3,C.ap.bssid,6)&&skb->len>=offset+8&&!memcmp(skb->data+offset,pae,8)){
    handle_eapol(skb->data+offset+8,skb->len-offset-8,decrypted);return;
  }
  if(C.state!=NW_STA_UP||!decrypted)return;
  if(group?(!iv||!group_valid(skb,hl)):!(st->flag&RX_FLAG_PN_VALIDATED))return;
  peer_frames++;to_eth(skb);
}
