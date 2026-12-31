// SPDX-License-Identifier: BSD-2-Clause-Patent
// The sums of WPA3 (Sae.cpp, Opd2515Sae.h). First the vectors of others, as in tests/wifi_host_test.cpp of the OPPO Pad Mini port; then this is the station for
// sae_maths.py, which has its own access point: each line a question, hexadecimal, and one line back.
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "Opd2515Sae.h"
#include "Sae.h"
using namespace opd2515_sae;
namespace opd2515_sae{unsigned roots;}
static uint8_t entropy[64];
extern "C" void PongWifiRandom(void *p,size_t n){if(n>sizeof entropy)abort();memcpy(p,entropy,n);}
#define CHECK(ok,...) do{checks++;if(!(ok)){printf("FAIL %s:%d: ",__func__,__LINE__);printf(__VA_ARGS__);puts("");exit(1);}}while(0)
static int checks;
static size_t bytes(const char *t,uint8_t *b,size_t most){size_t n=0;unsigned v;if(*t=='-')return 0;while(n<most&&sscanf(t+2*n,"%2x",&v)==1)b[n++]=uint8_t(v);return n;}
static bool is(const uint8_t *b,const char *hex){uint8_t want[128];const size_t n=bytes(hex,want,sizeof want);return !memcmp(b,want,n);}
static void say(const uint8_t *b,size_t n){for(size_t i=0;i<n;i++)printf("%02x",b[i]);}
static const uint8_t *text(const char *t){return reinterpret_cast<const uint8_t *>(t);}

static void vectors(){
 uint8_t d[64];
 sha256(nullptr,0,d);CHECK(is(d,"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"),"FIPS 180-4, nothing");
 sha256(text("abc"),3,d);CHECK(is(d,"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"),"FIPS 180-4, abc");
 hmacSha256(text("Jefe"),4,text("what do ya want for nothing?"),28,nullptr,0,d);CHECK(is(d,"5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"),"RFC 4231, 2");
 // AOSP wpa_supplicant_8, common_module_tests.c, sae_tests(), group 19
 const uint8_t sta[]={0,9,0x5b,0x66,0xec,0x1e},ap[]={0,0x0b,0x6b,0xd9,2,0x46};EcPoint p{};
 CHECK(derivePweH2e(text("byteme"),6,sta,ap,text("mekmitasdigoat" "psk4internet"),26,&p),"hashed point");u256ToBe(p.x,d);u256ToBe(p.y,d+32);
 CHECK(is(d,"c93049b9e64000f848201649e999f2b5c22dea69b5632c9df4d633b8aa1f6c1e" "73634e94b53d82e7383a8d258199d9dc1a5ee8269d060382ccbf33e614ff59a0"),"hashed point");
 // P-256: the base point, twice, as many times as there are points, and with its opposite
 static constexpr EcPoint G={{{0xf4a13945d898c296ULL,0x77037d812deb33a0ULL,0xf8bce6e563a440f2ULL,0x6b17d1f2e12c4247ULL}},{{0xcbb6406837bf51f5ULL,0x2bce33576b315eceULL,0x8ee7eb4a7c0f9e16ULL,0x4fe342e2fe1a7f9bULL}},false};
 EcPoint a,b;ecMul({{2,0,0,0}},G,&a);ecAdd(G,G,&b);CHECK(ecIsOnCurve(G)&&ecIsOnCurve(a)&&!u256Cmp(a.x,b.x)&&!u256Cmp(a.y,b.y),"twice");ecMul(kP256_Q,G,&a);CHECK(a.inf,"its order");ecNeg(G,&a);ecAdd(G,a,&b);CHECK(b.inf,"and its opposite");
}

// Whoever listens can take the time. The roots are nearly all of it, and each password needs the same number of them.
static void sameForAll(){
 const uint8_t a[]={2,0,0,0,0,1},b[]={2,0,0,0,0,2};EcPoint p{};
 for(int i=0;i<64;i++){
  char pass[16];const size_t n=size_t(snprintf(pass,sizeof pass,"password%d",i));
  opd2515_sae::roots=0;CHECK(derivePweHp(a,b,text(pass),n,&p)&&opd2515_sae::roots==40,"%s, searched point: %u roots",pass,opd2515_sae::roots);
  opd2515_sae::roots=0;CHECK(derivePweH2e(text("net"),3,a,b,text(pass),n,&p)&&opd2515_sae::roots==4,"%s, hashed point: %u roots",pass,opd2515_sae::roots);
 }
}

int main(){
 vectors();sameForAll();printf("vectors %d\n",checks);fflush(stdout);
 static char line[4096],w[8][1024];static uint64_t room[SaeWords];uint8_t f[256]={},out[SaeFrame];
 while(fgets(line,sizeof line,stdin)){
  sscanf(line,"%1023s %1023s %1023s %1023s %1023s %1023s %1023s",w[0],w[1],w[2],w[3],w[4],w[5],w[6]);
  if(!strcmp(w[0],"begin")){   // h2e own peer ssid password entropy
   uint8_t own[6],peer[6],ssid[32],pass[64]={};bytes(w[2],own,6);bytes(w[3],peer,6);const size_t n=bytes(w[4],ssid,32),m=bytes(w[5],pass,63);bytes(w[6],entropy,64);
   // exactly as long as they are, so that nothing behind them is read
   auto s=static_cast<uint8_t *>(malloc(n));auto q=static_cast<char *>(malloc(m));memcpy(s,ssid,n);memcpy(q,pass,m);memset(room,0xa5,sizeof room);
   printf("%d ",nw_sae_begin(room,own,peer,s,n,q,m,w[1][0]=='1'));free(s);free(q);say(out,nw_sae_commit(room,out));
  }else if(!strcmp(w[0],"commit")||!strcmp(w[0],"confirm")){   // the frame from its body on
   const size_t n=24+bytes(w[1],f+24,sizeof f-24);f[0]=0xb0;auto exact=static_cast<uint8_t *>(malloc(n));memcpy(exact,f,n);const bool first=!strcmp(w[0],"commit");
   const int r=first?nw_sae_heard_commit(room,exact,n):nw_sae_heard_confirm(room,exact,n);free(exact);printf("%d ",r);
   if(r==SaeCommitted)say(out,nw_sae_confirm(room,out));else if(r==SaeToken)say(out,nw_sae_commit(room,out));else if(r==SaeConfirmed){nw_sae_pmk(room,out);say(out,32);}
  }else if(!strcmp(w[0],"again"))say(out,nw_sae_confirm(room,out));
  else if(!strcmp(w[0],"ptk")){uint8_t pmk[32],a[6],o[6],an[32],sn[32],ptk[48];bytes(w[1],pmk,32);bytes(w[2],a,6);bytes(w[3],o,6);bytes(w[4],an,32);bytes(w[5],sn,32);nw_sae_ptk(pmk,a,o,an,sn,ptk);say(ptk,48);}
  puts("");fflush(stdout);
 }
}
