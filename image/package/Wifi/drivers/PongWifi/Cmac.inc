/* AES-128-CMAC (RFC 4493) over two pieces, after aes128Cmac() in Opd2515Wpa2.h of the OPPO Pad Mini port, with the AES of whoever
 * includes it: cmac_block() encrypts one block, also in place. */
static void cmac_double(uint8_t b[16]){
 unsigned carry=0;
 for(int i=15;i>=0;i--){const unsigned v=(unsigned)b[i]<<1|carry;b[i]=(uint8_t)v;carry=v>>8;}
 b[15]^=(uint8_t)(0x87u&(0u-carry));
}
static void cmac(const void *aes,const uint8_t *head,size_t hn,const uint8_t *src,size_t n,uint8_t mac[16]){
 uint8_t sub[16]={0},x[16]={0};
 unsigned at=0;
 cmac_block(aes,sub,sub);cmac_double(sub);
 for(size_t i=0;i<hn+n;i++){
  if(at==16){cmac_block(aes,x,x);at=0;}
  x[at++]^=i<hn?head[i]:src[i-hn];
 }
 if(at<16){x[at]^=0x80;cmac_double(sub);}
 for(unsigned i=0;i<16;i++)x[i]^=sub[i];
 cmac_block(aes,x,mac);
 for(volatile uint8_t *p=sub;p<sub+16;p++)*p=0;
}
