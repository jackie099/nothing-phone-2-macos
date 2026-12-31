/* A join and a leave as Linux 7.0.14 does them (net/mac80211/mlme.c), where
 * the shared station differed. */
/* kern.pong_wifi_fix, boot argument pong-wifi-fix. A bit that is off leaves
 * the shared station as it is:
 *  1 waits for the firmware go on when many received frames are queued
 *  2 the rates of a network are known before the first frame to it
 *  4 the channel of a network is the one it names, not the one it was heard on
 *  8 a link ends in the order of mac80211
 * 16 the access point is told when we leave
 * 32 the network's rules for sending, Rules.inc
 * 64 Wi-Fi 6, He.inc */
unsigned nw_wifi_fix = 127;
unsigned nw_wifi_ghost;          /* kern.pong_wifi_ghost: the next join, once, goes to an address that nobody has. 2: with the other band's rate too */
unsigned nw_wifi_band;           /* kern.pong_wifi_band: 0 any, 2 or 5: joins only in that band */
unsigned nw_wifi_join_acked[2];  /* authentication, association and goodbye frames that nobody / somebody acknowledged */
extern unsigned nw_wifi_full_waits,nw_wifi_rx_errors;
unsigned nw_wifi_mgmt_rate(void);
void nw_wifi_stale_rate(int);
void nw_wifi_country(const u8 letters[2],int sure);
static unsigned joins,joined,channel_moved,channel_refused,goodbyes;
static struct {u64 begun;unsigned no,frames,data,errors,acked,unacked,rate;int ghost;} J;

/* The channel a network is on. In the 2.4 GHz band a beacon is also heard two
 * or three channels beside its own. After cfg80211_get_bss_channel(): the
 * network's own word counts, 0 is not to be used. The old way took the
 * channel of the reception. A radio that is one channel off still gets the
 * slow answers to a join, but none of the faster data frames. */
static u32 home_channel(u32 heard,const u8 *ie,unsigned len){
  if(!(nw_wifi_fix&4)||heard>=5925)return heard;
  const struct element *e=cfg80211_find_elem_match(WLAN_EID_DS_PARAMS,ie,len,0,0,0);
  if(!e||e->datalen!=1){
    e=cfg80211_find_elem_match(WLAN_EID_HT_OPERATION,ie,len,0,0,0);
    if(!e||e->datalen<sizeof(struct ieee80211_ht_operation))return heard;
  }
  const unsigned n=e->data[0];
  const u32 own=heard>=4900?5000+5*n:n==14?2484:2407+5*n;
  if(own==heard)return heard;
  struct ieee80211_channel *ch=ieee80211_get_channel_khz(g_hw->wiphy,own*1000);
  if(!ch&&heard>=4900)return heard;
  if(!ch||(ch->flags&IEEE80211_CHAN_DISABLED)){channel_refused++;return 0;}
  channel_moved++;
  return own;
}
static u32 basic_rates(void){
  const enum nl80211_band band=C.ap.freq>=5925?NL80211_BAND_6GHZ:C.ap.freq>=4900?NL80211_BAND_5GHZ:NL80211_BAND_2GHZ;
  const u8 *e=find_ie(C.ap.ie,C.ap.ie_len,WLAN_EID_SUPP_RATES);
  struct ieee80211_supported_band *sb=g_hw->wiphy->bands[band];
  u32 mask=0;
  for(int i=0;e&&sb&&i<e[1];i++)if(e[2+i]&0x80){
    int rate=(e[2+i]&0x7f)*5;
    for(int k=0;k<sb->n_bitrates;k++)if(sb->bitrates[k].bitrate==rate)mask|=1u<<k;
  }
  return mask?mask:1;
}
/* Before the first frame, as ieee80211_prep_connection(). The driver sends all
 * management frames at the lowest of these rates, and keeps the rate over the
 * end of a link. Told only after the association, as the old way did, the
 * first frames of a join go out at the rate of the network before: after one
 * in the 2.4 GHz band that is a rate which the 5 GHz band does not have. */
static void tell_rates(void){
  if(!(nw_wifi_fix&2))return;
  g_vif->bss_conf.basic_rates=basic_rates();
  g_ops->link_info_changed(g_hw,g_vif,&g_vif->bss_conf,BSS_CHANGED_BSSID|BSS_CHANGED_BASIC_RATES|BSS_CHANGED_BEACON_INT);
}
/* As ieee80211_set_disassoc(): the access point hears that we leave, and that
 * frame is out before the station goes. Not when it has ended the link or is
 * silent, and not before the association. */
static void goodbye(void){
  if(!(nw_wifi_fix&16)||!g_vif->cfg.assoc||C.gone||!g_ops->flush)return;
  struct sk_buff *skb=new_frame(4);
  if(!skb)return;
  mgmt_header(skb,IEEE80211_FTYPE_MGMT|IEEE80211_STYPE_DEAUTH);
  const u8 reason[]={WLAN_REASON_DEAUTH_LEAVING,0};
  skb_put_data(skb,reason,sizeof reason);skb->mark=5;
  goodbyes++;tx_frame(skb);
  g_ops->flush(g_hw,g_vif,~0u,false);
}
/* A test of what happens when the access point disappears between the scan and
 * the join, without touching it. Nobody answers at a made-up local address. */
static void ghost(void){
  J.ghost=__atomic_exchange_n(&nw_wifi_ghost,0u,__ATOMIC_ACQ_REL);
  if(!J.ghost)return;
  PongWifiRandom(C.ap.bssid,6);
  C.ap.bssid[0]=2;
  if(J.ghost==2)nw_wifi_stale_rate(C.ap.freq>=4900);
}
static int other_band(u32 freq){return nw_wifi_band==2?freq>=4900:nw_wifi_band==5?freq<4900:0;}
/* Two lines for each join, without names or addresses. */
static void join_begins(void){
  J.no=++joins;J.begun=lx_now_ms();J.frames=nw_wifi_stats.frames;J.data=0;J.errors=nw_wifi_rx_errors;
  J.acked=nw_wifi_join_acked[1];J.unacked=nw_wifi_join_acked[0];J.rate=nw_wifi_mgmt_rate();
  lx_log(4,"wifi: join %u on %u MHz, width %s, rate code %x%s",J.no,C.ap.freq,width_name(g_width),J.rate,
    J.ghost==2?", test: nobody's address, rate of the other band":J.ghost?", test: nobody's address":"");
}
/* Which country is this? The firmware finds out by itself, but not while there is a link, and here the join to a known network comes during its
 * first scan. So as regulatory_hint_country_ie() of cfg80211 does it: the network we have joined says the country, the firmware has the rules for
 * it. If that one does not say it, the networks around do, when three or more name one and all of them the same: many access points say "US"
 * wherever they stand. Nothing else is taken from the element. Without an answer it stays with the rules of the whole world, the strictest.
 * After a join and after a scan. */
static const u8 *country_of(const u8 *ie,unsigned len){
  const u8 *e=find_ie(ie,len,WLAN_EID_COUNTRY);
  return e&&e[1]>=3&&e[2]>='A'&&e[2]<='Z'&&e[3]>='A'&&e[3]<='Z'?e+2:NULL;
}
unsigned nw_wifi_country_seen;  /* asked << 24 | networks << 16 | with a country << 8 | the same as the first */
void nw_wifi_tell_country(void){
  const u8 *own=C.state==NW_STA_UP?country_of(C.ap.ie,C.ap.ie_len):NULL;
  u8 one[2]={0,0};unsigned same=0,all=0;
  if(own){nw_wifi_country(own,1);return;}
  lock();
  for(int i=0;i<g_nbss;i++){
    const u8 *c=country_of(g_bss[i].ie,g_bss[i].ie_len);
    if(!c)continue;
    if(!all++)memcpy(one,c,2);
    same+=!memcmp(one,c,2);
  }
  unlock();
  nw_wifi_country_seen=((nw_wifi_country_seen>>24)+1)<<24|(unsigned)g_nbss<<16|all<<8|same;
  if(all>=3&&same==all)nw_wifi_country(one,0);
}
static void join_ends(int result){
  static const char *const steps[]={"off","idle","scan","authentication","association","keys","up"};
  if(!J.no)return;
  if(!result){joined++;nw_wifi_tell_country();}
  lx_log(4,"wifi: join %u %s in step %s after %u ms: tries %d, frames %u, data %u, receive errors %u, acknowledged %u of %u, handshake %d",
    J.no,result?"failed":"succeeded",C.state>=0&&C.state<(int)ARRAY_SIZE(steps)?steps[C.state]:"?",(unsigned)(lx_now_ms()-J.begun),C.tries<7?C.tries+1:8,
    nw_wifi_stats.frames-J.frames,J.data,nw_wifi_rx_errors-J.errors,nw_wifi_join_acked[1]-J.acked,
    nw_wifi_join_acked[1]-J.acked+nw_wifi_join_acked[0]-J.unacked,C.hs_stage);
  J.no=0;
}
/* For kern.pong_wifi_link and the statistics request, from any thread. */
int nw_wifi_join_text(char *out,unsigned n){
  return snprintf(out,n,"fix=%u joins=%u joined=%u goodbyes=%u frames(acked/not)=%u/%u channelMoved=%u channelRefused=%u fullWaits=%u rateCode=%x band=%u "
    "rules=%d/%x warn=%d sent(normal/background/video/voice)=%u/%u/%u/%u",
    nw_wifi_fix,joins,joined,goodbyes,nw_wifi_join_acked[1],nw_wifi_join_acked[0],channel_moved,channel_refused,nw_wifi_full_waits,nw_wifi_mgmt_rate(),nw_wifi_band,
    rules.count,rules.closed,g_vif?g_vif->bss_conf.use_cts_prot:0,rules.sent[0],rules.sent[1],rules.sent[2],rules.sent[3]);
}
