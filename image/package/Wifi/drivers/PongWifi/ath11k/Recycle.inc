/* Single lx dispatcher, the same ownership boundary as kfree_skb. Keep
 * only returned packet data (never live descriptors or an skb). Exact
 * size bins, bounded retention. Preserve the zeroed DMA contract. */
static u8 *rx_data[256], *small_data[65][8], *mtu_data[64];
static unsigned rx_n, small_n[65], mtu_n;
unsigned nw_wifi_reused, nw_wifi_allocated;
static u8 *packet_data(unsigned size) {
  u8 *p = NULL;
  if (size == 2208 && rx_n) p=rx_data[--rx_n];
  else if (size == 1612 && mtu_n) p=mtu_data[--mtu_n];
  else if (size<=256 && small_n[size/4]) p=small_data[size/4][--small_n[size/4]];
  size_t bytes=(size_t)size+sizeof(struct skb_shared_info)+64;
  if (p) { nw_wifi_reused++; memset(p,0,bytes); return p; }
  u64 bus;
  nw_wifi_allocated++;
  return lx_plat->dma_alloc(bytes,&bus);
}
static void return_data(struct sk_buff *s) {
  u8 *p=s->head;
  unsigned size=s->truesize;
  if (!p) return;
  if (s->end==p+size && !(size&3)) {
    if (size==2208 && rx_n<256) {rx_data[rx_n++]=p;return;}
    if (size==1612 && mtu_n<64) {mtu_data[mtu_n++]=p;return;}
    if (size<=256 && small_n[size/4]<8) {small_data[size/4][small_n[size/4]++]=p;return;}
  }
  lx_plat->dma_free(0,p,0);
}
