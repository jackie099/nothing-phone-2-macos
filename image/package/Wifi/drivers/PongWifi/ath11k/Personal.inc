/* WPA2-Personal, RSN descriptor v2. One key installation per association.
 * No open/legacy fallback. Fail closed on rekey rather than reuse a key
 * slot or reset any live packet counters. */
static u64 group_pn[17];
static int differs(const u8 *x,const u8 *y,unsigned len){
  volatile unsigned diff=0;
  while(len--)diff|=*x++ ^ *y++;
  return diff!=0;
}
static u64 packet_number(const u8 *iv){
  return (u64)iv[0]|(u64)iv[1]<<8|(u64)iv[4]<<16|(u64)iv[5]<<24|
         (u64)iv[6]<<32|(u64)iv[7]<<40;
}
static int group_valid(struct sk_buff *skb,unsigned hl){
  if(skb->len<hl+8||hl<24)return 0;
  const u8 *iv=skb->data+hl;
  if((iv[3]>>6)!=C.gtk_idx||!(iv[3]&0x20)||iv[2])return 0;
  unsigned tid=(skb->data[0]&0x80)?(skb->data[24]&15):16;
  u64 pn=packet_number(iv);
  if(pn<=group_pn[tid])return 0;
  group_pn[tid]=pn;
  return 1;
}
static void handle_eapol(const u8 *p,unsigned len){
  const struct eapol_key *k=(const void *)p;
  if((C.state!=NW_STA_KEYS&&C.state!=NW_STA_UP)||len<sizeof *k||
     (k->ver!=1&&k->ver!=2&&k->ver!=3)||k->type!=3||k->desc!=2)return;
  unsigned info=k->info[0]<<8|k->info[1], dlen=k->datalen[0]<<8|k->datalen[1];
  unsigned total=sizeof *k+dlen;
  if(total>len||total>512||total!=4u+(k->len[0]<<8)+k->len[1])return;
  u64 rc=be64(k->replay);
  if(C.have_replay&&rc<=C.replay)return;
  u8 buf[512]={0};
  struct eapol_key *o=(void *)buf;
  if(info==0x008a&&C.state==NW_STA_KEYS&&C.hs_stage<=1){
    if(k->keylen[0]||k->keylen[1]!=16)return;
    if(!C.ptk_ready||memcmp(C.anonce,k->nonce,32)){
      memcpy(C.anonce,k->nonce,32);make_nonce(C.snonce);derive_ptk();
    }
    C.replay=rc;C.have_replay=1;C.hs_stage=1;
    static const u8 rsn[]={WLAN_EID_RSN,20,1,0,0,15,172,4,1,0,0,15,172,4,1,0,0,15,172,2,0,0};
    o->ver=2;o->type=3;o->desc=2;o->len[1]=sizeof *o-4+sizeof rsn;
    o->info[0]=1;o->info[1]=10;
    memcpy(o->replay,k->replay,8);memcpy(o->nonce,C.snonce,32);
    o->datalen[1]=sizeof rsn;memcpy(o->data,rsn,sizeof rsn);
    sign(o,sizeof *o+sizeof rsn);
    send_eapol(o,sizeof *o+sizeof rsn);
    lx_log(6,"wifi: M1 received, M2 submitted");return;
  }
  if(!C.ptk_ready||(info!=0x13ca&&info!=0x1382))return;
  memcpy(buf,p,total);memset(o->mic,0,16);
  u8 mac[20];
  nw_hmac_sha1(C.ptk,16,buf,total,mac);
  if(differs(mac,k->mic,16)){lx_log(4,"wifi: MIC rejected");return;}
  if(info==0x1382){
    if(C.state==NW_STA_UP){lx_log(4,"wifi: group rekey requires reconnect");teardown(1,0);}
    return;
  }
  if(C.state!=NW_STA_KEYS||(C.hs_stage!=1&&C.hs_stage!=3)||
     memcmp(C.anonce,k->nonce,32)||k->keylen[0]||k->keylen[1]!=16||
     dlen<24||dlen>408||(dlen&7))return;
  u8 plain[400];
  if(nw_aes_unwrap(C.ptk+16,k->data,dlen,plain))return;
  const u8 *gtk=0,*rsn=find_rsn(C.ap.ie,C.ap.ie_len);
  int gtkid=0,match=0;
  for(unsigned i=0;i+2<=dlen-8;){
    unsigned tag=plain[i],sz=plain[i+1];
    if(tag==221&&!sz)break;
    if(i+2+sz>dlen-8)goto erase;
    if(tag==WLAN_EID_RSN){
      if(!rsn||match||sz!=rsn[1]||memcmp(plain+i,rsn,sz+2))goto erase;
      match=1;
    }
    if(tag==221&&sz>=4&&!memcmp(plain+i+2,OUI_RSN,3)&&plain[i+5]==1){
      if(gtk||sz!=22)goto erase;
      gtk=plain+i+8;gtkid=plain[i+6]&3;
    }
    i+=sz+2;
  }
  if(!match||!gtk||!gtkid)goto erase;
  if(C.hs_stage==3&&(C.gtk_idx!=gtkid||differs(C.gtk,gtk,16)))goto erase;
  C.replay=rc;
  memset(o,0,sizeof *o);o->ver=2;o->type=3;o->desc=2;o->len[1]=sizeof *o-4;
  o->info[0]=3;o->info[1]=10;memcpy(o->replay,k->replay,8);sign(o,sizeof *o);
  if(C.hs_stage==1){
    memcpy(C.gtk,gtk,16);C.gtk_len=16;C.gtk_idx=gtkid;
    u64 rsc=0;for(int j=5;j>=0;j--)rsc=(rsc<<8)|k->rsc[j];
    for(int i=0;i<17;i++)group_pn[i]=rsc;
    C.hs_stage=3;C.m4_done=0;C.m4_at=lx_now_ms();
  }
  send_eapol(o,sizeof *o);
  lx_log(6,"wifi: M3 verified, M4 submitted");
erase:
  memset(plain,0,sizeof plain);
}
