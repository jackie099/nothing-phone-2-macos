// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "Opd2515Sae.h"
#include "Sae.h"

extern "C" void PongWifiRandom(void *, size_t);
namespace {
using namespace opd2515_sae;
static_assert(sizeof(SaeSession)<=SaeWords*sizeof(uint64_t) && alignof(SaeSession)<=alignof(uint64_t));
SaeSession *session(uint64_t *room){return reinterpret_cast<SaeSession *>(room);}
const SaeSession *session(const uint64_t *room){return reinterpret_cast<const SaeSession *>(room);}
void wipe(void *p,size_t n){auto v=static_cast<volatile uint8_t *>(p);while(n--)*v++=0;}
// The sums leave the password's point and our two random numbers in their stack frames.
__attribute__((noinline)) void wipeStack(){uint8_t below[2176];wipe(below,sizeof below);}
}

extern "C" int nw_sae_begin(uint64_t *room,const uint8_t own[6],const uint8_t peer[6],const uint8_t *ssid,size_t n,const char *pass,size_t len,int h2e){
 uint8_t entropy[64];
 PongWifiRandom(entropy,sizeof entropy);
 const bool ok=saeInit(session(room),own,peer,ssid,n,reinterpret_cast<const uint8_t *>(pass),len,h2e!=0,entropy);
 wipe(entropy,sizeof entropy);wipeStack();
 return ok;
}
extern "C" unsigned nw_sae_commit(const uint64_t *room,uint8_t out[SaeFrame]){return saeBuildCommitFrame(session(room),out,SaeFrame,0);}
extern "C" unsigned nw_sae_confirm(uint64_t *room,uint8_t out[SaeFrame]){
 const unsigned n=saeBuildConfirmFrame(session(room),out,SaeFrame,0);
 session(room)->sendConfirm++;
 return n;
}
extern "C" int nw_sae_heard_commit(uint64_t *room,const uint8_t *frame,size_t n){
 uint8_t confirm[64];uint32_t len=0;   // built again when it is sent
 const SaeRxStatus is=saeProcessPeerCommit(session(room),frame,static_cast<uint32_t>(n),confirm,sizeof confirm,&len,0);
 wipeStack();
 return is==kSaeRxCommitOk?SaeCommitted:is==kSaeRxAntiClog?SaeToken:is==kSaeRxIgnore?SaeIgnored:SaeWrong;
}
extern "C" int nw_sae_heard_confirm(uint64_t *room,const uint8_t *frame,size_t n){
 const SaeRxStatus is=saeProcessPeerConfirm(session(room),frame,static_cast<uint32_t>(n));
 return is==kSaeRxConfirmOk?SaeConfirmed:is==kSaeRxIgnore?SaeIgnored:SaeWrong;
}
extern "C" void nw_sae_pmk(const uint64_t *room,uint8_t pmk[32]){memcpy(pmk,session(room)->pmk,32);}
extern "C" void nw_sae_ptk(const uint8_t pmk[32],const uint8_t ap[6],const uint8_t own[6],const uint8_t anonce[32],const uint8_t snonce[32],uint8_t ptk[48]){
 deriveWpa3Ptk(pmk,ap,own,anonce,snonce,ptk);
}
