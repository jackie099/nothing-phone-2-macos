/* Block acknowledgement for received frames, after Linux's net/mac80211/agg-rx.c.
 * An access point may put many frames into one transmission (an A-MPDU) only
 * after it has asked for that and we have agreed, for each traffic class. It
 * asks with an ADDBA request; the radio leaves the answer to us. Without an
 * answer every frame travels alone, with its own channel access, preamble and
 * acknowledgement. Sending aggregates is the firmware's own business. */
unsigned nw_wifi_agg=1;          /* kern.pong_wifi_agg: 0 no answer, 1 yes, 2..64 yes, with at most so many frames */
unsigned nw_wifi_answer_acked[2];/* answers that the access point did not / did acknowledge */
enum {BaAsked,BaAccepted,BaRepeated,BaDeclined,BaRefused,BaEnded,BaWeEnded,BaOther,BaBad,BaAction,BaUnusable,BaCounts};
static unsigned ba_counts[BaCounts];
static unsigned ba_last[7];      /* last request: tid, frames, immediate, A-MSDU, timeout, first number, our status */
static unsigned ap_seen[5];      /* the access point's elements: HT, VHT, HE, their length, our width */
static unsigned ba_limit(void){
  unsigned n=__atomic_load_n(&nw_wifi_agg,__ATOMIC_RELAXED);
  const unsigned most=C.sta&&C.sta->deflink.he_cap.has_he?IEEE80211_MAX_AMPDU_BUF_HE:IEEE80211_MAX_AMPDU_BUF_HT;   /* as ieee80211_rx_agg_session... of Linux */
  return n==1||n>most?most:n;
}
static void back_frame(const u8 *body,unsigned n){
  struct sk_buff *skb=new_frame(12);
  if(!skb)return;
  mgmt_header(skb,IEEE80211_FTYPE_MGMT|IEEE80211_STYPE_ACTION);
  skb_put_data(skb,body,n);
  if(body[0]==WLAN_CATEGORY_BACK&&body[1]==WLAN_ACTION_ADDBA_RESP)skb->mark=3;
  tx_frame(skb);
}
/* The class goes back to single frames. tell: the access point does not know. */
static void ba_stop(unsigned tid,int tell){
  if(!C.ba[tid].on)return;
  C.ba[tid].on=0;
  struct ieee80211_ampdu_params params={.action=IEEE80211_AMPDU_RX_STOP,.sta=C.sta,.tid=tid};
  if(g_ops->ampdu_action(g_hw,g_vif,&params))ba_counts[BaRefused]++;
  if(!tell)return;
  const u8 body[]={WLAN_CATEGORY_BACK,WLAN_ACTION_DELBA,0,tid<<4,WLAN_REASON_QSTA_NOT_USE,0};
  ba_counts[BaWeEnded]++;back_frame(body,sizeof body);
}
static void ba_stop_all(int tell){for(unsigned tid=0;tid<ARRAY_SIZE(C.ba);tid++)ba_stop(tid,tell);}
/* Watch.h: the access point starts again, with a window of its own. */
void nw_wifi_ba_again(void){if(C.state==NW_STA_UP)ba_stop_all(1);}
/* The switch was turned off on a live link. */
static void ba_tick(void){if(!ba_limit())ba_stop_all(1);}
static void ba_request(const u8 *b){
  const unsigned capab=b[3]|b[4]<<8,timeout=b[5]|b[6]<<8,ssn=(b[7]|b[8]<<8)>>4,limit=ba_limit();
  const unsigned tid=(capab&IEEE80211_ADDBA_PARAM_TID_MASK)>>2,asked=(capab&IEEE80211_ADDBA_PARAM_BUF_SIZE_MASK)>>6;
  unsigned status=WLAN_STATUS_REQUEST_DECLINED,size=!asked||asked>limit?limit:asked;
  ba_counts[BaAsked]++;
  const unsigned last[]={tid,asked,!!(capab&IEEE80211_ADDBA_PARAM_POLICY_MASK),capab&IEEE80211_ADDBA_PARAM_AMSDU_MASK,timeout,ssn,limit?0:~0u};
  memcpy(ba_last,last,sizeof last);
  if(!limit)return;   /* switched off: the access point gets no answer */
  if(tid<ARRAY_SIZE(C.ba)&&C.sta->deflink.ht_cap.ht_supported){
    if(!(capab&IEEE80211_ADDBA_PARAM_POLICY_MASK))status=WLAN_STATUS_INVALID_QOS_PARAM;
    else if(C.ba[tid].on&&C.ba[tid].token==b[2]){
      /* Our answer got lost. The window moves already, so leave it alone. */
      ba_counts[BaRepeated]++;
      if(C.ba[tid].timeout==timeout)status=WLAN_STATUS_SUCCESS;
      if(size>C.ba[tid].size)size=C.ba[tid].size;
    }else{
      ba_stop(tid,0);
      struct ieee80211_ampdu_params params={.action=IEEE80211_AMPDU_RX_START,.sta=C.sta,.tid=tid,.ssn=ssn,.buf_size=size,.timeout=timeout};
      if(g_ops->ampdu_action(g_hw,g_vif,&params))ba_counts[BaRefused]++;
      else{
        C.ba[tid].on=1;C.ba[tid].token=b[2];C.ba[tid].size=size;C.ba[tid].timeout=timeout;
        ba_counts[BaAccepted]++;status=WLAN_STATUS_SUCCESS;
      }
    }
  }
  if(status)ba_counts[BaDeclined]++;
  ba_last[6]=status;
  /* The hardware splits A-MSDUs inside an A-MPDU too (SUPPORTS_AMSDU_IN_AMPDU). */
  const unsigned grant=IEEE80211_ADDBA_PARAM_AMSDU_MASK|IEEE80211_ADDBA_PARAM_POLICY_MASK|tid<<2|size<<6;
  const u8 body[]={WLAN_CATEGORY_BACK,WLAN_ACTION_ADDBA_RESP,b[2],status,0,grant,grant>>8,timeout,timeout>>8};
  back_frame(body,sizeof body);
}
/* An action frame of our access point, from the category on. Runs where keys are installed too: outer loop only. */
static void on_action(const u8 *b,unsigned n){
  if(n<2){ba_counts[BaBad]++;return;}
  if(b[0]==WLAN_CATEGORY_SA_QUERY&&C.sta->mfp){sa_heard(b,n);return;}
  if(b[0]!=WLAN_CATEGORY_BACK){ba_counts[BaAction]++;return;}
  if(n<(b[1]==WLAN_ACTION_DELBA?6:9))ba_counts[BaBad]++;
  else if(b[1]==WLAN_ACTION_ADDBA_REQ)ba_request(b);
  else if(b[1]==WLAN_ACTION_DELBA){
    /* Bit 3: the sender of the data ends it. Otherwise it is about what we send, which the firmware handles. */
    const unsigned tid=b[3]>>4;
    if(!(b[3]&8)||tid>=ARRAY_SIZE(C.ba))ba_counts[BaOther]++;
    else{ba_counts[BaEnded]++;ba_stop(tid,0);}
  }else ba_counts[BaOther]++;
}
static void note_ap(void){
  static const u8 he[]={WLAN_EID_EXT_HE_CAPABILITY};
  const unsigned v[]={!!find_ie(C.ap.ie,C.ap.ie_len,WLAN_EID_HT_CAPABILITY),!!find_ie(C.ap.ie,C.ap.ie_len,WLAN_EID_VHT_CAPABILITY),
    !!cfg80211_find_elem_match(WLAN_EID_EXTENSION,C.ap.ie,C.ap.ie_len,he,1,0),C.ap.ie_len,(unsigned)g_width};
  memcpy(ap_seen,v,sizeof v);
}
/* For kern.pong_wifi_link and the statistics request, from any thread. No names or addresses. */
int nw_wifi_agg_text(char *out,unsigned n){
  const unsigned *v=ba_counts,*l=ba_last;
  int at=snprintf(out,n,"agg=%u ap(ht/vht/he/bytes)=%u/%u/%u/%u width=%s asked=%u accepted=%u repeated=%u declined=%u refused=%u "
    "answerAcked=%u/%u ended=%u weEnded=%u other=%u short=%u otherAction=%u dataRefused=%u last(tid/frames/immediate/amsdu/timeout/first/status)=%u/%u/%u/%u/%u/%u/%d agreed=",
    nw_wifi_agg,ap_seen[0],ap_seen[1],ap_seen[2],ap_seen[3],width_name(ap_seen[4]),v[BaAsked],v[BaAccepted],v[BaRepeated],v[BaDeclined],v[BaRefused],
    nw_wifi_answer_acked[1],nw_wifi_answer_acked[1]+nw_wifi_answer_acked[0],v[BaEnded],v[BaWeEnded],v[BaOther],v[BaBad],v[BaAction],v[BaUnusable],
    l[0],l[1],l[2],l[3],l[4],l[5],(int)l[6]);
  for(unsigned tid=0;tid<ARRAY_SIZE(C.ba)&&at>0&&at<(int)n;tid++)
    at+=snprintf(out+at,n-at,"%s%u",tid?"/":"",C.ba[tid].on?C.ba[tid].size:0);
  return at;
}
