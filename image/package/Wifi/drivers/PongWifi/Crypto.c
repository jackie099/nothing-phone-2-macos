/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <sys/param.h>
#include <sys/systm.h>
#include <libkern/crypto/crypto_internal.h>
#include <corecrypto/ccmode.h>
#include "Profile.h"
#include "nw_crypto.h"
#include "Sae.h"

int wifi_crypto_ready(void);
int wifi_crypto_ready(void){
 return g_crypto_funcs && g_crypto_funcs->ccsha1_di && g_crypto_funcs->cchmac_fn &&
        g_crypto_funcs->ccaes_ecb_decrypt && g_crypto_funcs->ccaes_ecb_decrypt->block_size==16 &&
        g_crypto_funcs->ccaes_ecb_decrypt->size<=512;
}
void nw_hmac_sha1(const uint8_t *key,size_t klen,const uint8_t *src,size_t len,uint8_t out[20]){
 uint8_t mac[20];
 g_crypto_funcs->cchmac_fn(g_crypto_funcs->ccsha1_di,klen,key,len,src,mac);
 memcpy(out,mac,sizeof mac);wifi_clear(mac,sizeof mac);
}
/* Use the station's PBKDF2 and PTK framing over the registered HMAC.
 * AES block decryption below is only used inside RFC 3394 unwrap. */
#include "Derive.inc"
int nw_aes_unwrap(const uint8_t kek[16],const uint8_t *in,size_t len,uint8_t *out){
 const struct ccmode_ecb *mode=g_crypto_funcs->ccaes_ecb_decrypt;
 if(len<24||len>408||(len&7))return -1;
 ccecb_ctx_decl(512,ctx);
 uint8_t a[8],b[16];
 size_t n=len/8-1;
 int result=-1;
 if(mode->init(mode,ctx,16,kek))goto done;
 memcpy(a,in,8);memcpy(out,in+8,n*8);
 for(size_t t=n*6;t;t--){
  size_t off=8*((t-1)%n);
  for(unsigned j=0;j<8;j++)b[j]=a[j]^(uint8_t)(t>>(56-8*j));
  memcpy(b+8,out+off,8);
  if(mode->ecb(ctx,1,b,b))goto done;
  memcpy(a,b,8);memcpy(out+off,b+8,8);
 }
 unsigned mismatch=0;
 for(unsigned j=0;j<8;j++)mismatch|=a[j]^0xa6;
 if(!mismatch)result=0;
done:
 if(result)wifi_clear(out,n*8);
 wifi_clear(ctx,512);wifi_clear(a,sizeof a);wifi_clear(b,sizeof b);
 return result;
}
static void cmac_block(const void *aes,const uint8_t in[16],uint8_t out[16]){
 const struct ccmode_ecb *mode=g_crypto_funcs->ccaes_ecb_encrypt;
 mode->ecb(aes,1,in,out);
}
#include "Cmac.inc"
int nw_aes_cmac(const uint8_t key[16],const uint8_t *head,size_t hn,const uint8_t *src,size_t n,uint8_t mac[16]){
 const struct ccmode_ecb *mode=g_crypto_funcs?g_crypto_funcs->ccaes_ecb_encrypt:NULL;
 if(!mode||mode->block_size!=16||mode->size>512)return -1;
 ccecb_ctx_decl(512,ctx);
 const int bad=mode->init(mode,ctx,16,key);
 if(!bad)cmac(ctx,head,hn,src,n,mac);
 wifi_clear(ctx,512);
 return bad?-1:0;
}
