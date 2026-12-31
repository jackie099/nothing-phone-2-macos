/* WPA2-Personal, RSN descriptor v2, and with SAE descriptor v0 (Sae.inc). No open/legacy fallback. In a mixed WPA/WPA2
 * network only the broadcasts come in TKIP, see group_tkip in pong_wifi_station.py.
 * Renewals on a live link: a new group key goes in beside the one in use,
 * a new four-way handshake replaces the pairwise key once the access point
 * has message 4. An installed key is never installed again, so no live
 * packet counter is ever reset. Anything a renewal cannot finish drops the
 * link, and the retry joins again, as with the switch off. */
unsigned nw_wifi_rekey;       /* kern.pong_wifi_rekey: 1 group key, 2 pairwise key */
unsigned nw_wifi_rekey_test;  /* kern.pong_wifi=7..9: 1 made-up key, 2 ask for a group key, 3 for a handshake; =13: 4 */
enum {RekeyGroup,RekeySame,RekeyPair,RekeyFailed,RekeyBadMic,RekeyReplayed,RekeyPlain,
      RekeyAsked,RekeyMs,RekeyOldFrames,RekeyFrames,RekeyCounts=RekeyFrames+4};
static unsigned rekeys[RekeyCounts];
/* For kern.pong_air and the statistics request, from any thread. frames: group
 * frames taken per key index 1/2/3, frames below the packet counter. */
int nw_wifi_rekey_text(char *out,unsigned n){
  unsigned v[RekeyCounts];
  for(int i=0;i<RekeyCounts;i++)v[i]=__atomic_load_n(rekeys+i,__ATOMIC_RELAXED);
  return snprintf(out,n,"rekey=%u group=%u same=%u pair=%u rejoined=%u badMic=%u replayed=%u plain=%u asked=%u "
    "installMs=%u groupFrames=%u/%u/%u oldFrames=%u",nw_wifi_rekey,v[RekeyGroup],v[RekeySame],v[RekeyPair],
    v[RekeyFailed],v[RekeyBadMic],v[RekeyReplayed],v[RekeyPlain],v[RekeyAsked],v[RekeyMs],
    v[RekeyFrames+1],v[RekeyFrames+2],v[RekeyFrames+3],v[RekeyOldFrames]);
}
static u64 group_pn[4][17];   /* per key index: 0 is the pairwise key's */
static int differs(const u8 *x,const u8 *y,unsigned len){
  volatile unsigned diff=0;
  while(len--)diff|=*x++ ^ *y++;
  return diff!=0;
}
/* TKIP has the lowest byte third, after a byte that repeats the second. */
static u64 packet_number(const u8 *iv,int tkip){
  return (u64)iv[tkip?2:0]|(u64)iv[tkip?0:1]<<8|(u64)iv[4]<<16|(u64)iv[5]<<24|
         (u64)iv[6]<<32|(u64)iv[7]<<40;
}
/* The access point goes on with the old group key until every station has the
 * new one, so each installed index counts for itself. */
static int group_valid(struct sk_buff *skb,unsigned hl){
  if(skb->len<hl+8||hl<24)return 0;
  const u8 *iv=skb->data+hl;
  unsigned idx=iv[3]>>6;
  int tkip=group_tkip();
  if(!C.gtk_key[idx]||!(iv[3]&0x20)||(!tkip&&iv[2]))return 0;
  if(C.group_hold&&idx==(unsigned)C.gtk_idx){
    if(lx_now_ms()<C.group_hold)return 0;
    C.group_hold=0;
  }
  unsigned tid=(skb->data[0]&0x80)?(skb->data[24]&15):16;
  u64 pn=packet_number(iv,tkip);
  if(pn<=group_pn[idx][tid]){rekeys[RekeyOldFrames]++;
    if(rekeys[RekeyOldFrames]<=10)lx_log(4,"wifi: old group frame, index %u tid %u number %u, have %u, current index %u",idx,tid,(unsigned)pn,(unsigned)group_pn[idx][tid],(unsigned)C.gtk_idx);
    return 0;}
  group_pn[idx][tid]=pn;
  rekeys[RekeyFrames+idx]++;
  return 1;
}
static void set_group_pn(unsigned idx,const u8 *rsc){
  u64 pn=0;
  for(int j=5;j>=0;j--)pn=pn<<8|rsc[j];
  for(int i=0;i<17;i++)group_pn[idx][i]=pn;
}
/* The unwrapped key data of message 3 or of a group message: one
 * group key, and no RSN element but the one of the scan. Returns the key's
 * index byte, a reserved byte and the key. With SAE also the key for the
 * goodbyes to everybody, and the second RSN element (RSNXE) has to be that of
 * the scan too: who cut it out of the beacons wanted the weaker exchange. */
static const u8 *group_kde(const u8 *kd,unsigned len,int *match,const u8 **igtk){
  const u8 *found=0,*rsn=find_rsn(C.ap.ie,C.ap.ie_len);
  int more=0;
  for(unsigned i=0;i+2<=len;){
    unsigned tag=kd[i],sz=kd[i+1];
    if(tag==221&&!sz)break;
    if(i+2+sz>len)return 0;
    if(tag==WLAN_EID_RSN){
      if(!rsn||*match||sz!=rsn[1]||memcmp(kd+i,rsn,sz+2))return 0;
      *match=1;
    }
    if(tag==221&&sz>=4&&!memcmp(kd+i+2,OUI_RSN,3)&&kd[i+5]==1){
      if(found||sz!=6+group_len()||!(kd[i+6]&3))return 0;
      found=kd+i+6;
    }
    if(C.sae.on&&tag==WLAN_EID_RSNX){
      if(more||sz+2>sizeof C.ap.rsnxe||memcmp(kd+i,C.ap.rsnxe,sz+2))return 0;
      more=1;
    }
    if(C.sae.on&&tag==221&&sz>=4&&!memcmp(kd+i+2,OUI_RSN,3)&&kd[i+5]==9){
      if(*igtk||sz!=28||kd[i+6]<4||kd[i+6]>5||kd[i+7])return 0;
      *igtk=kd+i+6;
    }
    i+=sz+2;
  }
  return C.sae.on&&*match&&C.ap.rsnxe[1]&&!more?0:found;
}
/* The group key of a live link. The same key again, from a repeated message
 * or in message 3 of a pairwise renewal, only gets its answer: installing it
 * would let recorded frames in once more (CVE-2017-13078, -13080). */
static int renew_group(const u8 *kde,const u8 *rsc){
  int idx=kde[0]&3;
  const u8 *key=kde+2;
  for(int i=1;i<4;i++)if(C.gtk_key[i]&&!differs(C.gtk_key[i]->key,key,16)){
    if(i!=idx)return -EINVAL;
    rekeys[RekeySame]++;
    return 0;
  }
  u64 start=lx_now_ms();
  int r=install_key(0,idx,key,group_len());
  if(r)return r;
  rekeys[RekeyMs]=lx_now_ms()-start;
  set_group_pn(idx,rsc);
  /* An access point that keeps to one index replaces the key in use. Frames
   * decrypted with the old key may still be queued: their high packet
   * numbers must not count for the new one. */
  if(idx==C.gtk_idx)C.group_hold=lx_now_ms()+100;
  C.gtk_idx=idx;
  rekeys[RekeyGroup]++;
  lx_log(4,"wifi: new group key installed, index %u starts at %u",(unsigned)idx,(unsigned)group_pn[idx][16]);
  return 0;
}
static void renewal_failed(void){
  rekeys[RekeyFailed]++;
  lx_log(4,"wifi: key renewal failed, joining again");
  teardown(1,0);
}
/* Messages 2 and 4, the answer to a group message and our own requests. */
static void reply(const u8 *kck,unsigned info,const u8 *replay,int with_rsn){
  u8 buf[sizeof(struct eapol_key)+OwnMost]={0};
  struct eapol_key *o=(void *)buf;
  unsigned n=with_rsn?own_rsn(o->data):0;
  if(n)n+=own_rsnxe(o->data+n);
  info=key_info(info);
  o->ver=2;o->type=3;o->desc=2;o->len[1]=sizeof *o-4+n;
  o->info[0]=info>>8;o->info[1]=info;memcpy(o->replay,replay,8);
  if(n){memcpy(o->nonce,C.snonce,32);o->datalen[1]=n;}
  sign(kck,o,sizeof *o+n);
  send_eapol(o,sizeof *o+n);
}
static void handle_eapol(const u8 *p,unsigned len,int decrypted){
  const struct eapol_key *k=(const void *)p;
  if(!C.secure||(C.state!=NW_STA_KEYS&&C.state!=NW_STA_UP)||len<sizeof *k||
     (k->ver!=1&&k->ver!=2&&k->ver!=3)||k->type!=3||k->desc!=2)return;
  int up=C.state==NW_STA_UP;
  unsigned info=k->info[0]<<8|k->info[1], dlen=k->datalen[0]<<8|k->datalen[1];
  unsigned total=sizeof *k+dlen;
  if(total>len||total>512||total!=4u+(k->len[0]<<8)+k->len[1])return;
  u64 rc=be64(k->replay);
  if(C.have_replay&&rc<=C.replay){
    if(up)rekeys[RekeyReplayed]++;
    return;
  }
  /* The handshake signs with the key it is making. On a live link that is
   * not yet the key in use, see derive_ptk. */
  const u8 *ptk=up?C.next_ptk:C.ptk;
  /* Message 1 has no MIC. On a live link only the old key's encryption shows
   * that it comes from the access point. It may carry the secure bit then. */
  if(info==key_info(0x008a)||(up&&info==key_info(0x028a))){
    if(k->keylen[0]||k->keylen[1]!=16||(!up&&C.hs_stage>1))return;
    if(up){
      if(!(nw_wifi_rekey&2)||(C.hs_stage==3&&!memcmp(C.anonce,k->nonce,32)))return;
      if(!decrypted){rekeys[RekeyPlain]++;return;}
      if(!C.pmk_kept){renewal_failed();return;}
    }
    if(!C.ptk_ready||C.hs_stage==4||memcmp(C.anonce,k->nonce,32)){
      memcpy(C.anonce,k->nonce,32);make_nonce(C.snonce);derive_ptk();
      if(up)nw_wifi_m4_cookie=(nw_wifi_m4_cookie+8u)|4u;
    }
    C.replay=rc;C.have_replay=1;C.hs_stage=1;C.m4_done=0;C.m4_at=lx_now_ms();
    reply(ptk,up?0x030a:0x010a,k->replay,1);
    lx_log(6,"wifi: M1 received, M2 submitted");return;
  }
  /* A group message, its reserved bits (index, install) ignored as 802.11 asks. */
  int group=(info&~0x70u)==key_info(0x1382);
  if(!C.ptk_ready||(!group&&info!=key_info(0x13ca)))return;
  if(group)ptk=C.ptk;
  else if(C.hs_stage!=1&&C.hs_stage!=3)return;
  u8 buf[512]={0};
  memcpy(buf,p,total);memset(((struct eapol_key *)buf)->mic,0,16);
  u8 mac[20];
  if(mic_of(ptk,buf,total,mac)||differs(mac,k->mic,16)){
    if(up)rekeys[RekeyBadMic]++;
    lx_log(4,"wifi: MIC rejected");return;
  }
  if(group&&!up)return;
  if(group&&!(nw_wifi_rekey&1)){
    lx_log(4,"wifi: group rekey requires reconnect");teardown(1,0);return;
  }
  if(!group&&(memcmp(C.anonce,k->nonce,32)||k->keylen[0]||k->keylen[1]!=16))return;
  u8 plain[400];
  int match=0;
  const u8 *kde=0,*igtk=0;
  if(dlen>=24&&dlen<=408&&!(dlen&7)&&!nw_aes_unwrap(ptk+16,k->data,dlen,plain))
    kde=group_kde(plain,dlen-8,&match,&igtk);
  if(up){
    /* The MIC is right: this is the access point's key, and without it the
     * link is of no use. */
    if(!kde||(!group&&!match)||renew_group(kde,k->rsc)){renewal_failed();goto erase;}
    C.replay=rc;
    if(igtk)take_igtk(igtk);
    if(group){reply(ptk,0x0302,k->replay,0);goto erase;}
  }else{
    if(!kde||!match)goto erase;
    if(C.hs_stage==3&&(C.gtk_idx!=(kde[0]&3)||differs(C.gtk,kde+2,16)))goto erase;
    C.replay=rc;
    if(igtk)take_igtk(igtk);
  }
  if(C.hs_stage==1){
    if(!up){
      C.gtk_len=group_len();memcpy(C.gtk,kde+2,C.gtk_len);C.gtk_idx=kde[0]&3;
      set_group_pn(C.gtk_idx,k->rsc);
    }
    C.hs_stage=3;C.m4_done=0;C.m4_at=lx_now_ms();
  }
  reply(ptk,0x030a,k->replay,0);
  lx_log(6,"wifi: M3 verified, M4 submitted");
erase:
  memset(plain,0,sizeof plain);
}
/* The access point changes to the new pairwise key when it has message 4, so
 * ours goes in on that frame's acknowledgement. One command replaces index 0:
 * removing the old key first would let queued frames out in the clear. */
static void pairwise_tick(u64 now){
  if(C.hs_stage==3&&C.m4_done){
    C.m4_done=0;
    /* As mac80211: no agreement on aggregates outlives the key. Frames that
     * wait in the reorder window have packet numbers of the old one. The
     * access point asks again. */
    ba_stop_all(1);
    if(!differs(C.next_ptk+32,C.ptk+32,16)||install_key(1,0,C.next_ptk+32,16)){renewal_failed();return;}
    memcpy(C.ptk,C.next_ptk,sizeof C.ptk);memset(C.next_ptk,0,sizeof C.next_ptk);
    C.hs_stage=4;
    rekeys[RekeyPair]++;
    lx_log(6,"wifi: new pairwise key installed");
  }else if(C.hs_stage!=4&&now-C.m4_at>=8000){
    /* No message 3: both sides still have the old key. No acknowledgement of
     * message 4: nobody knows which key the access point uses. */
    if(C.hs_stage==3){renewal_failed();return;}
    memset(C.next_ptk,0,sizeof C.next_ptk);C.hs_stage=4;
  }
}
/* Outer loop only. 1: a random key at an index the access point does not use
 * now, to see that the radio takes a second group key while traffic flows.
 * It never sends with it, and its next key for that index replaces it.
 * 2, 3: an EAPOL-Key request, the standard way of a station to ask for new
 * keys. It is signed with this link's key, not with the passphrase.
 * 4: a random pairwise key. The radio and the access point go on as if all were
 * well, and nothing comes back: for Watch.h. */
static void rekey_test(unsigned what){
  if(C.state!=NW_STA_UP||C.hs_stage!=4)return;
  if(what==4){
    u8 key[16];
    PongWifiRandom(key,sizeof key);
    if(install_key(1,0,key,sizeof key))renewal_failed();
    memset(key,0,sizeof key);
    return;
  }
  if(what==1){
    u8 kde[2+32]={0};
    static const u8 rsc[8];
    int used=C.gtk_idx;
    kde[0]=used==1?2:1;PongWifiRandom(kde+2,group_len());
    int r=renew_group(kde,rsc);
    memset(kde,0,sizeof kde);
    if(r)renewal_failed();else C.gtk_idx=used;
    return;
  }
  u8 n[8];
  put_be64(n,lx_now_ms());   /* only has to grow */
  reply(C.ptk,what==3?0x0b0a:0x0b02,n,0);
  rekeys[RekeyAsked]++;
}
