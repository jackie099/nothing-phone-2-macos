/* Our slice words against the ones that Linux's own table and formulas give, and the list of registers we may touch. */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned u32;
enum { LLCC_CPUSS=1,LLCC_VIDSC0,LLCC_AUDIO,LLCC_MDMHPGRW,LLCC_MODHW,LLCC_CMPT,LLCC_GPUHTW,LLCC_GPU,LLCC_MMUHWT,LLCC_DISP,LLCC_MDMPNG,LLCC_AUDHW,LLCC_CVP,LLCC_MODPE,LLCC_APTCM,LLCC_WRCACHE,LLCC_CVPFW,LLCC_CPUSS1,LLCC_CAMEXP0,LLCC_CPUMTE,LLCC_CPUHWT,LLCC_CAMEXP1,LLCC_AENPU };
#include "sm8450.inc"
#include "PongLlccTable.h"
#define CHECK(x) do { n++; if(!(x)) {printf("FAILED line %d: %s\n",__LINE__,#x);exit(1);} } while(0)
int main(void) {
    int n=0,init=0; const int count=sizeof(sm8450_data)/sizeof(sm8450_data[0]);
    for(int i=0;i<PongLlccSlices;i++) { const struct pong_llcc_slice *s=&pong_llcc_slice[i]; const struct llcc_slice_config *c=NULL;
        for(int k=0;k<count;k++)if(sm8450_data[k].slice_id==s->id)c=&sm8450_data[k];
        CHECK(c); u32 a1=c->cache_mode | c->probe_target_ways<<2 | c->fixed_size<<3 | c->priority<<4 | ((c->max_cap*1024/4)>>6)<<16, a0=(c->res_ways&0xffff) | c->bonus_ways<<16;
        CHECK(a1==pong_llcc_word1(s,4)); CHECK(a0==pong_llcc_word0(s)); CHECK(c->retain_on_pc==s->retain); CHECK(c->write_scid_en==s->write_en); CHECK(!c->dis_cap_alloc && !c->write_scid_cacheable_en);
        CHECK(c->activate_on_init==(s->group==PongLlccCpu)); init+=s->group==PongLlccCpu; CHECK((s->group==PongLlccGpu)==(c->usecase_id==LLCC_GPU || c->usecase_id==LLCC_GPUHTW)); }
    for(int k=0;k<count;k++)init-=sm8450_data[k].activate_on_init; CHECK(init==0);
    int r=0,w=0; for(u32 at=0;at<PongLlccWindow+0x1000;at++) { if(pong_llcc_ours(at,false)) {r++;CHECK(!(at&3) && at<PongLlccWindow);} if(pong_llcc_ours(at,true)) {w++;CHECK(!(at&3) && at<PongLlccWindow);} }
    CHECK(r==4+1+3*PongLlccSlices); CHECK(w==4+3*PongLlccSlices); CHECK(!pong_llcc_ours(0x34000,true)); CHECK(!pong_llcc_ours(0x3400c,false)); CHECK(!pong_llcc_ours(30*0x1000,true)); CHECK(!pong_llcc_ours(9*0x1000,true));
    printf("%d checks passed, %d registers readable, %d writable\n",n,r,w); }
