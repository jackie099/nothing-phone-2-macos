// SPDX-License-Identifier: BSD-2-Clause-Patent
// Stock Cape DRV2 TCS config <2 3 0 2 1 2 3 0 4 1>. The first
// cell of each pair is the TYPE. Offsets accumulate in property order.
// Only TCS 0, 1 and 2 are active. Never inspect 3..7.
static constexpr size_t rsc_irq=0xd00;
static constexpr size_t active_base(unsigned i) {return rsc_irq+i*0x2a0;}
static bool valid_corner(const PongPowerResource &rail,unsigned index)
{
    return index<16 && 2*index+1<rail.bytes &&
        (!index || rail.aux[2*index] || rail.aux[2*index+1]);
}
static bool active_vote(bool read,uint32_t &mx,uint32_t &cx)
{
    const uint32_t version=rd(rsc,0),caps=rd(rsc,0xc);
    const unsigned major=(version>>16)&255;
    // Admit only the controller layout matching the donor's 20-byte commands.
    if (failure() || major!=2 || ((caps>>12)&63)<8 || ((caps>>27)&31)<2) {
        record("refuse DRV2 layout",1,version,caps);return false;
    }
    if(!read && (!valid_corner(inputs.mx,mx) || !valid_corner(inputs.cx,cx))) return false;
    unsigned slot=3;
    const unsigned pending=rd(rsc,rsc_irq+4);
    for(unsigned i=0;i<3;i++) {
        const auto at=active_base(i);
        // No other DRV2 owner may have a transaction in flight.
        if (!rd(rsc,at+0x18) || (rd(rsc,at+0x14)&(1u<<24))) {
            record("refuse busy active TCS",1,i,pending);return false;
        }
        if(!(pending&(1u<<i)) && !rd(rsc,at+0x1c) && !rd(rsc,at+0x14)) slot=i;
    }
    if(slot>=3 || failure()) {record("no idle active TCS",1,pending);return false;}
    const unsigned irq=1u<<slot;
    const size_t tcs=active_base(slot);
    const uint32_t addresses[]={inputs.mx.address,inputs.cx.address};
    const uint32_t values[]={mx,cx};
    const unsigned irq_prev=rd(rsc,rsc_irq)&irq,waitmask=rd(rsc,tcs+0x10);
    uint32_t saved[2][3];
    for(unsigned i=0;i<2;i++) for(unsigned j=0;j<3;j++)
        saved[i][j]=rd(rsc,tcs+0x30+20*i+4*j);
    if(failure() || (rd(rsc,rsc_irq+4)&irq) || !rd(rsc,tcs+0x18) ||
       rd(rsc,tcs+0x14) || rd(rsc,tcs+0x1c)) return false;
    record("DRV2 active TCS",0,slot,version);
    wr(rsc,rsc_irq,rd(rsc,rsc_irq)&~irq);
    if(failure() || (rd(rsc,rsc_irq)&irq)) return false;
    for (unsigned i=0;i<2;i++) {
        wr(rsc,tcs+0x30+20*i,read?0x108:0x10108);
        wr(rsc,tcs+0x34+20*i,addresses[i]);
        if (!read) wr(rsc,tcs+0x38+20*i,values[i]);
    }
    wr(rsc,tcs+0x10,3);
    wr(rsc,tcs+0x1c,3);
    if(rd(rsc,tcs+0x1c)!=3 || rd(rsc,tcs+0x10)!=3) return false;
    wr(rsc,tcs+0x14,1u<<16);
    if (!poll(rsc,tcs+0x14,~0u,1u<<16,500)) return false;
    wr(rsc,tcs+0x14,(1u<<16)|(1u<<24));
    bool progressed=false,complete=false;
    for(unsigned n=0;n<10000 && !failure();n++) {
        const bool issued=(rd(rsc,tcs+0x3c)&0x10100)==0x10100 &&
            (rd(rsc,tcs+0x50)&0x10100)==0x10100;
        if (!issued || !rd(rsc,tcs+0x18)) progressed=true;
        else if (progressed || (rd(rsc,rsc_irq+4)&irq)) {complete=true;break;}
        IODelay(10);
    }
    if (!complete || failure()) {record("ARC uncertain, retain",1,slot);return false;}
    if (read) {mx=rd(rsc,tcs+0x40);cx=rd(rsc,tcs+0x54);}
    wr(rsc,tcs+0x14,1u<<16);
    if (!poll(rsc,tcs+0x14,~0u,1u<<16,500)) return false;
    wr(rsc,tcs+0x14,0);
    if (!poll(rsc,tcs+0x14,~0u,0,500)) return false;
    wr(rsc,tcs+0x1c,0);
    if (!poll(rsc,tcs+0x1c,~0u,0,500)) return false;
    wr(rsc,rsc_irq+8,irq);
    if (!poll(rsc,rsc_irq+4,irq,0,500)) return false;
    for(unsigned i=0;i<2;i++) for(unsigned j=0;j<3;j++)
        wr(rsc,tcs+0x30+20*i+4*j,saved[i][j]);
    wr(rsc,tcs+0x10,waitmask);
    wr(rsc,rsc_irq,(rd(rsc,rsc_irq)&~irq)|irq_prev);
    if ((rd(rsc,rsc_irq)&irq)!=irq_prev || failure()) return false;
    const bool ok=valid_corner(inputs.mx,mx) && valid_corner(inputs.cx,cx);
    record(read?"ARC read MX CX":"ARC write MX CX",ok?0:1,mx,cx);
    return ok;
}
