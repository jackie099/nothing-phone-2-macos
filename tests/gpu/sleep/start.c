/* The GMU's start with the IFPC message told, refused, unanswered and left out. The board's own PongAdrenoGmu.c and PongAdrenoHfi.c against
 * a small GMU: it takes each message from the queue in memory, notes it and answers. No firmware file is needed. */
#include "PongAdrenoGmu.h"
#include "PongAdrenoRegisters.h"
#include <stdalign.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(x) do {if(!(x)) {fprintf(stderr,"%s:%d: %s\n",__FILE__,__LINE__,#x);exit(1);}} while(0)
#define GMU(r) ((r)-0x68000/4)
static alignas(16384) uint32_t hfi[4096];
static uint32_t regs[0x40000/4];
static uint64_t time_us;
static unsigned refuse,silent,count,told[16],oob;     /* refuse, silent: which message */
static uint32_t body[16][160];
static int ready(void *c) {(void)c;return 0;}
static int barrier(void *c) {(void)c;return 0;}
static int publish(void *c,void *m,size_t n) {(void)c;(void)m;(void)n;return 0;}
static int now(void *c,uint64_t *v) {(void)c;*v=time_us;return 0;}
static int wait_us(void *c,unsigned us) {(void)c;time_us+=us;return 0;}
static int read32(void *c,unsigned w,size_t at,uint32_t *v)
{
    (void)c;
    CHECK(w==PongGpuGmu && !(at&3) && at/4<sizeof regs/4);
    *v=regs[at/4];
    return 0;
}
static int write32(void *c,unsigned w,size_t at,uint32_t v)
{
    (void)c;
    CHECK(w==PongGpuGmu && !(at&3) && at/4<sizeof regs/4);
    if(at/4==GMU(GEN7_GMU_GMU2HOST_INTR_CLR)) {regs[GMU(GEN7_GMU_GMU2HOST_INTR_INFO)]&=~v;return 0;}
    if(at/4!=GMU(GEN7_GMU_HOST2GMU_INTR_SET)) {regs[at/4]=v;return 0;}
    if(v==1u<<30) {oob=1;regs[GMU(GEN7_GMU_GMU2HOST_INTR_INFO)]|=1u<<31;}
    if(v==1u<<31)oob=0;
    return 0;
}
static int bell(void *c)
{
    (void)c;
    const uint32_t *in=hfi+212+hfi[16];
    const unsigned id=in[0]&255,words=(in[0]>>8)&255;
    CHECK(count<16);
    told[count]=id;
    memcpy(body[count++],in+1,(words-1)*4);
    hfi[16]=hfi[17];
    if(id==silent)return 0;
    uint32_t *out=hfi+212+1024+hfi[29];
    out[0]=0x10300;out[1]=in[0];out[2]=id==refuse;
    hfi[29]+=4;
    return 0;
}
static alignas(8) uint8_t db[0x20000];
static void le(uint8_t *p,unsigned n,unsigned v) {for(unsigned i=0;i<n;i++)p[i]=(uint8_t)(v>>(8*i));}
static PongPowerInputs power(void)
{
    static const uint16_t levels[]={0,0x30,0x38,0x40,0x50,0x60,0x80,0x90,0xc0,0xe0,0x100,0x140,0x180,0x1a0};
    static const char *const names[]={"gfx.lvl","mx.lvl","cx.lvl","SH0","MC0","ACV","CN0"};
    le(db,4,1);le(db+4,4,0x0c0330db);
    for(unsigned i=0;i<2;i++) {
        uint8_t *r=db+8+16*i;
        le(r,2,i?5:3);le(r+2,2,i?72:0);le(r+4,2,256);le(r+6,2,i?4:3);
    }
    for(unsigned i=0;i<7;i++) {
        uint8_t *row=db+144+24*i,*aux=db+400+i*32;
        memcpy(row,names[i],strlen(names[i]));
        le(row+16,4,(i<3?0x30000:0x50000)+4*i);
        le(row+20,2,i<3?sizeof levels:8);le(row+22,2,32*i);
        if(i<3)memcpy(aux,levels,sizeof levels);
        else {le(aux,4,1000000);le(aux+4,2,4);}
    }
    PongPowerInputs in;
    CHECK(!PongAdrenoReadPowerInputs(db,sizeof db,PongAdrenoChipId,&in));
    return in;
}
static PongGpuStatus start(PongGpuGmuDevice *g,PongGpuPowerResult *r,const PongPowerInputs *in,unsigned tell,unsigned no,unsigned mute)
{
    memset(regs,0,sizeof regs);
    regs[GMU(GEN7_GMU_CM3_FW_INIT_RESULT)]=0x100;regs[GMU(GEN7_GMU_HFI_CTRL_STATUS)]=1;
    refuse=no;silent=mute;count=oob=0;time_us=1;
    *g=(PongGpuGmuDevice){.io={NULL,ready,read32,write32,barrier,publish,now,wait_us},.attempted=1,.fw_ready=1,.hfi_ready=1,.ifpc=tell};
    CHECK(!PongAdrenoHfiInitializeStopped(&g->hfi,hfi,sizeof hfi,0x60002000,NULL,bell));
    return PongAdrenoGmuStartPower(g,in,11,r);
}
static int sent(unsigned n,const unsigned *ids)
{
    if(n!=count)return 0;
    for(unsigned i=0;i<n;i++)if(told[i]!=ids[i])return 0;
    return 1;
}
int main(void)
{
    const PongPowerInputs in=power();
    PongGpuGmuDevice g;PongGpuPowerResult r,h;
    const unsigned old[]={4,3,14,30,10},with[]={4,3,11,14,30,10};
    CHECK(!start(&g,&r,&in,0,0,0) && !PongAdrenoGmuHoldGpu(&g,&h));
    CHECK(sent(5,old) && !g.ifpc && r.acknowledged==4 && r.published==4 && g.gpu_held && oob);
    puts("PASS left out: the old start, message by message");
    CHECK(!start(&g,&r,&in,1,0,0) && !PongAdrenoGmuHoldGpu(&g,&h));
    CHECK(sent(6,with) && g.ifpc==2 && r.acknowledged==5 && r.published==5 && g.gpu_held && oob);
    CHECK(body[2][0]==9 && body[2][1]==1 && body[2][2]==0x1680);
    CHECK(body[4][0]==1 && body[4][1]==2 && body[4][2]==2);
    puts("PASS told: before CORE_FW_START, and OOB_GPU stays with us");
    CHECK(!start(&g,&r,&in,1,11,0) && !PongAdrenoGmuHoldGpu(&g,&h));
    CHECK(sent(6,with) && g.ifpc==3 && r.acknowledged==5 && r.published==5 && g.gpu_held && !g.poisoned && !g.hfi.poisoned && !g.hfi.pending_header);
    puts("PASS refused: the start goes on without it");
    for(unsigned i=0;i<6;i++)if(with[i]!=11) {
        PongGpuStatus s=start(&g,&r,&in,1,with[i],0);
        if(!s)s=PongAdrenoGmuHoldGpu(&g,&h);
        CHECK(s && g.poisoned && !g.gpu_held && count==i+1);
    }
    puts("PASS any other refusal ends the start");
    CHECK(start(&g,&r,&in,1,0,11)==PongGpuTimeout && g.poisoned && count==3 && time_us>=1000000 && time_us<1100000);
    puts("PASS no answer to it ends the start after 1 s");
}
