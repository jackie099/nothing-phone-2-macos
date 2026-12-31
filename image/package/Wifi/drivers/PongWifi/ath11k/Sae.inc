/* WPA3-Personal: SAE (802.11-2020, 12.4) and protected management frames, in the order of Linux 7.0.14 (net/mac80211 mlme.c, rx.c, wpa.c)
 * and wpa_supplicant. Only for a network that has no pre-shared key: one with both is joined with WPA2 as ever, see rsn_check(). The sums are
 * in Opd2515Sae.h, behind Sae.h. With SAE the handshake of Personal.inc signs with AES-CMAC, and its message 3 brings one key more: for the
 * goodbyes that go to everybody (IGTK). ath11k has no place for that key, so those are checked here, as Linux does it. */
enum { SaeAnswerMs = 2000, SaeStepMs = 6000, SaeTokens = 4, SaeComebacks = 2, SaeComebackMs = 5000, QueryEveryMs = 200, QueryMs = 1000, QueryPauseMs = 10000 };

/* 0 when the element offers SAE and no pre-shared key, CCMP for all frames and protected management frames, with the cipher for those that we know. */
static int sae_check(const u8 *e){
  static const u8 ccmp[]={0,0x0f,0xac,4},bip[]={0,0x0f,0xac,6};
  if(!e||e[1]<8||e[2]!=1||e[3]||memcmp(e+4,ccmp,4))return -1;
  const u8 *p=e+8,*end=e+2+e[1];
  int ours=0,sae=0,psk=0;
  unsigned n=p[0]|p[1]<<8;
  for(p+=2;n;n--,p+=4){if(end-p<4)return -1;ours|=!memcmp(p,ccmp,4);}
  if(end-p<2)return -1;
  n=p[0]|p[1]<<8;
  for(p+=2;n;n--,p+=4){
    if(end-p<4)return -1;
    if(memcmp(p,OUI_RSN,3))continue;
    sae|=p[3]==8;psk|=p[3]==2||p[3]==6;
  }
  if(!ours||!sae||psk||end-p<2||!(p[0]&0x80))return -2;
  p+=2;
  if(end-p<2)return 0;
  n=p[0]|p[1]<<8;p+=2;
  if((unsigned)(end-p)<n*16)return -1;
  p+=n*16;
  return end-p>=4&&memcmp(p,bip,4)?-2:0;
}
/* Which of several access points of one name: first with a pre-shared key, then with SAE, then what we cannot do. macOS sends a derived key
 * instead of the password when it knows one, and that is of no use for SAE. */
static int worth(const struct bss *b){
  const u8 *e=find_rsn(b->ie,b->ie_len);
  return !rsn_check(e)?2:!g_join.raw_pmk&&!sae_check(e)?1:0;
}

int nw_wifi_sae(void){return C.state==NW_STA_UP&&C.sae.on;}

/* ---- authentication ---- */
/* A newer access point says that it takes the hashed point (H2E): then it is that, and our later frames say so too. */
static int sae_begin(void){
  const u64 at=lx_now_ms();
  C.sae.h2e=C.ap.rsnxe[1]&&(C.ap.rsnxe[2]&0x20);
  const int ok=nw_sae_begin(C.sae.room,g_vif->addr,C.ap.bssid,C.ssid,C.ssid_len,g_join.pass,g_join.pass_len,C.sae.h2e);
  lx_log(4,"wifi: SAE, %s, %u ms",C.sae.h2e?"hashed point":"searched point",(unsigned)(lx_now_ms()-at));
  return ok;
}
static void sae_send(void){
  u8 f[SaeFrame];
  const unsigned n=C.sae.confirm?nw_sae_confirm(C.sae.room,f):nw_sae_commit(C.sae.room,f);
  struct sk_buff *skb=n>24?new_frame(n):0;
  if(!skb)return;
  mgmt_header(skb,IEEE80211_FTYPE_MGMT|IEEE80211_STYPE_AUTH);
  skb_put_data(skb,f+24,n-24);skb->mark=5;
  C.sae.unacked=nw_wifi_join_acked[0];
  tx_frame(skb);
}
/* The access point has the same sums to do: it gets two seconds for an answer. A frame that nobody acknowledged goes out again sooner. */
static void sae_tick(u64 now){
  if(now-C.last_tx<(nw_wifi_join_acked[0]!=C.sae.unacked?STEP_TIMEOUT_MS:SaeAnswerMs))return;
  if(now-C.started>=SaeStepMs){connect_done(NW_RES_TIMEOUT);return;}
  C.tries++;sae_send();
}
/* These frames are not protected, anybody can send one. So a commit that makes no sense, or our own sent back, is as good as none, and a
 * confirm counts only after a commit that was in order. Its first one ends the exchange either way: the sums do not allow a second guess. */
static void sae_heard(const struct sk_buff *skb){
  const u8 *b=skb->data+24;
  if(skb->len<30||b[0]!=WLAN_AUTH_SAE||b[1])return;
  const unsigned step=b[2]|b[3]<<8,status=b[4]|b[5]<<8;
  if(step==1&&!C.sae.confirm){
    if(status&&status!=WLAN_STATUS_ANTI_CLOG_REQUIRED&&status!=WLAN_STATUS_SAE_HASH_TO_ELEMENT){
      lx_log(4,"wifi: SAE refused: %u",status);connect_done(NW_RES_REJECTED);return;
    }
    const int is=nw_sae_heard_commit(C.sae.room,skb->data,skb->len);
    if(is==SaeToken){
      if(++C.sae.tokens>SaeTokens)connect_done(NW_RES_REJECTED);else sae_send();
    }else if(is==SaeCommitted){
      C.sae.confirm=1;C.tries=0;C.started=lx_now_ms();sae_send();
    }else lx_log(4,"wifi: SAE commit of no use, status %u, %u bytes",status,skb->len);
    return;
  }
  if(step!=2||!C.sae.confirm)return;
  if(status&&status!=WLAN_STATUS_UNSPECIFIED_FAILURE&&status!=WLAN_STATUS_CHALLENGE_FAIL){
    lx_log(4,"wifi: SAE refused: %u",status);connect_done(NW_RES_REJECTED);return;
  }
  const int is=status?SaeWrong:nw_sae_heard_confirm(C.sae.room,skb->data,skb->len);
  if(is==SaeIgnored)return;
  if(is!=SaeConfirmed){lx_log(4,"wifi: SAE, another password, status %u",status);connect_done(NW_RES_BAD_KEY);return;}
  nw_sae_pmk(C.sae.room,C.pmk);memset(C.sae.room,0,sizeof C.sae.room);
  if(set_sta_state(IEEE80211_STA_AUTH)){connect_done(NW_RES_FAILED);return;}
  C.state=NW_STA_ASSOC;C.tries=0;C.started=lx_now_ms();send_assoc();
}
/* An access point that still has a link with us, one that ended without a goodbye, asks that one first and tells us when to come again. */
static int sae_comeback(const struct sk_buff *skb,unsigned status){
  if(!C.sae.on||status!=WLAN_STATUS_ASSOC_REJECTED_TEMPORARILY)return 0;
  const u8 *e=find_ie(skb->data+30,skb->len-30,WLAN_EID_TIMEOUT_INTERVAL);
  if(!e||e[1]!=5||e[2]!=WLAN_TIMEOUT_ASSOC_COMEBACK)return 0;
  const u64 ms=((u64)(e[3]|e[4]<<8|e[5]<<16)|(u64)e[6]<<24)*1024/1000;
  if(ms>SaeComebackMs||C.sae.comebacks++>=SaeComebacks)return 0;
  C.last_tx=lx_now_ms();C.sae.wait=ms;
  lx_log(4,"wifi: the access point asks us to come again in %u ms",(unsigned)ms);
  return 1;
}

/* ---- protected management frames ---- */
/* Goodbyes and action frames to the access point. The radio encrypts and adds the check, but like Linux we make room for the packet number
 * and write it. They have a count of their own. Returns the key, which ath11k wants with the frame. */
static struct ieee80211_key_conf *robust_out(struct sk_buff *skb){
  if(!C.sta||!C.sta->mfp||!C.ptk_key||!ieee80211_is_robust_mgmt_frame(skb))return 0;
  ((struct ieee80211_hdr *)skb->data)->frame_control|=cpu_to_le16(IEEE80211_FCTL_PROTECTED);
  u8 *p=skb_push(skb,8);
  memmove(p,p+8,24);
  const u64 pn=++C.robust_sent;
  const u8 iv[8]={pn,pn>>8,0,0x20,pn>>16,pn>>24,pn>>32,pn>>40};
  memcpy(p+24,iv,8);
  return C.ptk_key;
}
/* A goodbye to everybody ends with an element that has a number and a CMAC over the frame, made with the IGTK. */
static int goodbye_valid(struct sk_buff *skb){
  if(skb->len<26+18)return 0;
  u8 *e=skb->data+skb->len-18,aad[20],mac[16],said[8];
  const unsigned at=(e[2]|e[3]<<8)-4u;
  u64 n=0;
  if(e[0]!=WLAN_EID_MMIE||e[1]!=16||at>1||!C.igtk[at].on)return 0;
  for(int i=5;i>=0;i--)n=n<<8|e[4+i];
  if(n<=C.igtk[at].pn)return 0;
  memcpy(said,e+10,8);memset(e+10,0,8);
  memcpy(aad,skb->data,2);aad[1]&=(u8)~((IEEE80211_FCTL_RETRY|IEEE80211_FCTL_PM|IEEE80211_FCTL_MOREDATA)>>8);
  memcpy(aad+2,skb->data+4,18);
  if(nw_aes_cmac(C.igtk[at].key,aad,sizeof aad,skb->data+24,skb->len-24,mac)||differs(mac,said,8))return 0;
  C.igtk[at].pn=n;
  return 1;
}
/* From message 3 or a group message: number of the key, 2 bytes, the last packet number, 6, and the key. The same key again keeps its count. */
static void take_igtk(const u8 *kde){
  const unsigned at=kde[0]-4u;
  u64 n=0;
  if(C.igtk[at].on&&!differs(C.igtk[at].key,kde+8,16))return;
  for(int i=5;i>=0;i--)n=n<<8|kde[2+i];
  memcpy(C.igtk[at].key,kde+8,16);C.igtk[at].pn=n;C.igtk[at].on=1;
}
/* "Do you know us?" and the answer to it, only on a protected link. */
static void sa_query(u8 what,const u8 *id){
  const u8 body[]={WLAN_CATEGORY_SA_QUERY,what,id[0],id[1]};
  back_frame(body,sizeof body);
}
static void sa_ask(void){
  const unsigned n=C.query.first+C.query.asked++;
  const u8 id[]={n,n>>8};
  C.query.last=lx_now_ms();
  sa_query(WLAN_ACTION_SA_QUERY_REQUEST,id);
}
static void sa_heard(const u8 *b,unsigned n){
  if(n<4||C.state!=NW_STA_UP)return;
  if(b[1]==WLAN_ACTION_SA_QUERY_REQUEST)sa_query(WLAN_ACTION_SA_QUERY_RESPONSE,b+2);
  else if(b[1]==WLAN_ACTION_SA_QUERY_RESPONSE&&(u16)((b[2]|b[3]<<8)-C.query.first)<C.query.asked){
    C.query.asked=0;lx_log(4,"wifi: the access point still knows us");
  }
}
/* An access point that has forgotten us, after a new start, can only say so in the clear, and so can anybody else. Ask it: who has the keys
 * answers. Nobody does: the link is gone. */
static void sa_doubt(unsigned reason){
  const u64 now=lx_now_ms();
  if(C.state!=NW_STA_UP||C.query.asked||(C.query.begun&&now-C.query.begun<QueryPauseMs)||
     (reason!=WLAN_REASON_CLASS2_FRAME_FROM_NONAUTH_STA&&reason!=WLAN_REASON_CLASS3_FRAME_FROM_NONASSOC_STA))return;
  lx_log(4,"wifi: a goodbye in the clear, reason %u: asking the access point",reason);
  C.query.begun=now;C.query.reason=reason;PongWifiRandom(&C.query.first,sizeof C.query.first);
  sa_ask();
}
static void sa_tick(u64 now){
  if(!C.query.asked)return;
  if(now-C.query.begun>=QueryMs){lx_log(4,"wifi: the access point does not know us");C.gone=1;teardown(1,C.query.reason);}
  else if(now-C.query.last>=QueryEveryMs)sa_ask();
}
/* A management frame on a protected link, 1: go on with it. Goodbyes and action frames count only with the keys, once there are any. The radio
 * has decrypted ours and left the packet number and the check in it: they go, and it looks as on any other link. */
static int robust_in(struct sk_buff *skb,int group,int decrypted){
  struct ieee80211_hdr *h=(void *)skb->data;
  const int end=ieee80211_is_deauth(h->frame_control)||ieee80211_is_disassoc(h->frame_control);
  if(!ieee80211_is_robust_mgmt_frame(skb))return !group;
  if(group)return end&&C.state==NW_STA_UP&&goodbye_valid(skb);
  if(!ieee80211_has_protected(h->frame_control)){
    if(!C.ptk_key)return end;
    if(end&&skb->len>=26)sa_doubt(skb->data[24]|skb->data[25]<<8);
    return 0;
  }
  const u8 *iv=skb->data+24;
  if(!decrypted||!C.ptk_key||skb->len<24+8+8+2||(iv[3]&0xe0)!=0x20)return 0;
  const u64 pn=packet_number(iv,0);
  if(pn<=C.robust_heard)return 0;
  C.robust_heard=pn;
  h->frame_control&=~cpu_to_le16(IEEE80211_FCTL_PROTECTED);
  memmove(skb->data+8,skb->data,24);
  skb_pull(skb,8);skb_trim(skb,skb->len-8);
  return 1;
}
