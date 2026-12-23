/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include <stdint.h>
#include <stddef.h>
struct WifiProfile {uint8_t ssid[32];char pass[63];unsigned ssidLen,passLen;};
static inline void wifi_clear(void *p,size_t len){
 volatile unsigned char *v=(volatile unsigned char *)p;
 while(len--)*v++=0;
}
/* Exactly two LF-terminated lines. The second line is a WPA2 passphrase,
 * never an open-network request, raw PSK or shell expression. */
static inline int parse_profile(const uint8_t *buf,size_t n,struct WifiProfile *out){
 if(n<11||n>97||buf[n-1]!='\n')return 0;
 size_t split=0;
 while(split<n&&buf[split]!='\n'){
  if(!buf[split]||buf[split]=='\r')return 0;
  ++split;
 }
 if(!split||split>32||split+10>n||n-split-2>63)return 0;
 for(size_t i=split+1;i<n-1;i++)if(buf[i]<32||buf[i]>126)return 0;
 out->ssidLen=split;out->passLen=n-split-2;
 __builtin_memcpy(out->ssid,buf,split);__builtin_memcpy(out->pass,buf+split+1,out->passLen);
 return 1;
}
