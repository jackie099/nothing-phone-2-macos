// SPDX-License-Identifier: BSD-2-Clause-Patent
// Isolated instance of the board's DRV2 active TCS transport.
// Its two arguments are LMX, LCX here. Never write GPU MX or CX.
#include "../Gpu/PongAdrenoPower.h"
namespace Proxy {
static uint32_t db[0x20000/4];
static uintptr_t rsc;
static PongPowerInputs inputs;
static PongPowerResource xo;
static unsigned lmx,lcx,previousMx,previousCx;
static bool voted;
static uint32_t rd(uintptr_t va,size_t off) {
    return adspRead((volatile uint32_t *)(va+off));
}
static void wr(uintptr_t va,size_t off,uint32_t value) {
    adspWrite((volatile uint32_t *)(va+off),value);
}
static bool poll(uintptr_t va,size_t off,uint32_t mask,uint32_t value,unsigned loops) {
    for (unsigned i=0;i<loops && !failure();++i) {
        if ((rd(va,off)&mask)==value) return true;
        IODelay(1);
    }
    return false;
}
static void record(const char *name,unsigned err,unsigned a=0,unsigned b=0) {
    IOLog("pong-adsp: %s err=%u a=%u b=%u\n",name,err,a,b);
}
#include "../Gpu/PongActiveVote.inc"

static unsigned half(const uint8_t *p) {return p[0]|(unsigned)p[1]<<8;}
static bool find(const char *name,PongPowerResource &result,unsigned &corner)
{
    const uint8_t *base=(const uint8_t *)db;
    unsigned found=0;
    for (unsigned i=0;i<8;++i) {
        const uint8_t *row=base+8+16*i;
        if (!half(row)) break;
        if (half(row)!=3) continue; // ARC
        unsigned headers=144+half(row+2),aux=144+half(row+4),count=half(row+6);
        if (headers+24*count>sizeof(db)) return false;
        for (unsigned j=0;j<count;++j) {
            const uint8_t *e=base+headers+j*24;
            if (memcmp(e,name,8)) continue;
            unsigned addr=Query::get(e+16),len=half(e+20),at=aux+half(e+22);
            if (++found!=1 || (addr&0xffff0003)!=0x30000 || at+len>sizeof(db)) return false;
            if (&result==&xo) {
                // clk-rpmh.c DEFINE_CLK_RPMH_ARC bi_tcxo has fixed enable
                // value 3. The clock may have no voltage corner table.
                static const uint8_t clockStates[]={0,0,1,0,2,0,3,0};
                result={addr,clockStates,sizeof clockStates};
                corner=3;
                continue;
            }
            if (
                len<4 || len>32 || (len&1) || half(base+at)) return false;
            // Linux q6v5_pas requests INT_MAX, rpmhpd clamps to the
            // highest populated stock ARC index. No raw voltage request.
            result={addr,base+at,len};
            corner=0;
            for (unsigned k=1;k<len/2;k++) {
                unsigned level=half(base+at+2*k);
                if (!level) break;
                if (level>448 || level<half(base+at+2*k-2)) return false;
                corner=k;
            }
        }
    }
    return found==1 && corner;
}
static bool survey(uintptr_t dbVA,uintptr_t rscVA)
{
    rsc=rscVA;
    unsigned clock=0;
    for (unsigned i=0;i<sizeof(db)/4 && !failure();++i) db[i]=rd(dbVA,4*i);
    if (failure() || !db[0] || db[1]!=0x0c0330db ||
        !find("lmx.lvl",inputs.mx,lmx) || !find("lcx.lvl",inputs.cx,lcx) ||
        !find("xo.lvl\0",xo,clock) || clock!=3 ||
        xo.address==inputs.mx.address || xo.address==inputs.cx.address ||
        inputs.mx.address==inputs.cx.address) return false;
    IOLog("pong-adsp: stock LMX=%x/%u LCX=%x/%u\n",inputs.mx.address,lmx,inputs.cx.address,lcx);
    return true;
}
struct Lease {
    bool held=pong_adsp_take_tcs();
    ~Lease() {if (held) pong_adsp_drop_tcs();}
};
static bool start() {
    Lease lease;
    if (!lease.held) return false;
    if (!active_vote(true,previousMx,previousCx) ||
        previousMx>lmx || previousCx>lcx || !active_vote(false,lmx,lcx)) return false;
    // Hold the stock XO enable shared with other APSS clients. LMX
    // stays at the same corner throughout this second transaction.
    auto saved=inputs.cx;
    inputs.cx=xo;
    unsigned on=3;
    bool ok=active_vote(false,lmx,on);
    inputs.cx=saved;
    if (!ok) return false;
    voted=true;
    return true;
}
static bool handover() {
    if (!voted) return true;
    Lease lease;
    if (!lease.held) return false;
    voted=false;
    return active_vote(false,previousMx,previousCx);
}
}
