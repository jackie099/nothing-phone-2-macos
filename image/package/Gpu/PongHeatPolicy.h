/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * How much clock a temperature leaves (kern.pong_heat). Numbers only, no hardware and no kernel calls here, so that
 * tests/power can run all of it on the Mac against a made-up phone that warms up.
 *
 * One line for all: up to 85 C everything, from there 5 percent of the top clock less per degree, so half of it at 95 C.
 * Where the numbers come from:
 *   sm8450.dtsi       CPU passive 90 and 95 C, critical 110; GPU passive 85, hot 90, critical 110; memory 90
 *   stock-cape.dts    GPU 95 C; memory 90 C, which also slows the A710s and the X2; a CPU core is taken away at 110 C; 115 reset
 * The hardware's own limiter (LMh) acts near 95 C, and PongGovernor.h answers its signal with the lowest GPU clock for 2 s.
 * With this line a phone that is too hot settles between 86 and 92 C, below all of that.
 *
 * The clock moves one row at a time. Down as long as the temperature asks for less. Up only when 3 C more would still leave
 * the next row, and then slowly: so the reading's noise and its delay cannot make the clock swing. */
#ifndef PONG_HEAT_POLICY_H
#define PONG_HEAT_POLICY_H
#include "PongHeat.h"
#include "PongTemps.h"

/* The sensors of each group, one bit per place in pong_tsens[]. The cpuss ones lie at the L3 cache between the big cores. */
static const struct pong_heat_group {
    const char *name;
    uint16_t sensors[PongTsensControllers];
    uint16_t least;     // permille of the top clock that are left up to 100 C
    uint8_t first;      // lowest row, also above 100 C
    bool ddr,skin;      // also slowed by hot memory, as in the stock device tree; and by a warm case
} pong_heat_group[PongHeatGroups]={
    {"A510",{0x0000,0x001e},350,0,false,false},
    {"A710",{0x07fe,0x0000},350,0,true,true},
    {"X2",  {0x381e,0x0000},350,0,true,true},
    {"GPU", {0xc000,0x0000},350,1,false,true},
    {"MEM", {0x0001,0x0201},600,4,false,false},     // Level 5 from 88 C, 4 from 92 C, never less: the disk needs that
};
enum { PongHeatDdr=9 };                             // Its place in the second controller
enum {
    PongHeatStart=850,PongHeatSafe=950,PongHeatHot=1000,    // 0.1 C. Safe: what a group counts as that cannot be read
    PongHeatBack=30,                                        // 3 C
    PongHeatCool=750,PongHeatUpMs=2000,                     // Up once in 2 s, but at every step when it is cool again
    PongHeatMissed=4,                                       // So many readings without an answer are forgiven
    PongHeatSame=30,                                        // and so many in which not one of 16 sensors moved by 0.1 C
};
/* What temperature t leaves of the top clock, in permille. */
static inline unsigned pong_heat_share(int t,unsigned least) {
    if(t<=PongHeatStart)return 1000;
    if(t>PongHeatHot)return 0;
    const int left=1000-5*(t-PongHeatStart);
    return left>(int)least?(unsigned)left:least;
}
/* The same for the case, from `start` on: 4 percent per degree, never less than 60 percent. start 0: no such limit. */
static inline unsigned pong_heat_skin_share(int t,int start) {
    if(!start || t<=start)return 1000;
    return t>=start+100?600:(unsigned)(1000-4*(t-start));
}
/* The lowest row with at least this share of the top clock. */
static inline unsigned pong_heat_row(const uint32_t *clock,unsigned first,unsigned top,unsigned share) {
    unsigned row=first;
    while(row<top && (uint64_t)clock[row]*1000<(uint64_t)clock[top]*share)row++;
    return row;
}

struct pong_heat_now {
    uint64_t ms;
    int tenths[PongHeatGroups];     // Hottest sensor of the group, 0.1 C
    bool known[PongHeatGroups];
    int skin,start;                 // The case, and where its limit begins
};
struct pong_heat_state {
    unsigned row,missed;
    uint64_t at;                    // When the row last changed
};
/* The highest row allowed from now on. One step per reading. */
static inline unsigned pong_heat_next(struct pong_heat_state *s,unsigned g,const uint32_t *clock,unsigned top,const struct pong_heat_now *n) {
    const struct pong_heat_group *group=&pong_heat_group[g];
    if(s->row>top)s->row=top;
    s->missed=n->known[g]?0:s->missed+1;
    if(s->missed && s->missed<PongHeatMissed)return s->row;
    const int t=s->missed?PongHeatSafe:n->tenths[g];
    unsigned share=pong_heat_share(t,group->least),back=pong_heat_share(t+PongHeatBack,group->least);
    if(group->skin) {
        const unsigned skin=pong_heat_skin_share(n->skin,n->start),skin_back=pong_heat_skin_share(n->skin+PongHeatBack/3,n->start);
        if(skin<share)share=skin;
        if(skin_back<back)back=skin_back;
    }
    if(s->row>pong_heat_row(clock,group->first,top,share))s->row--;
    else if(s->row<pong_heat_row(clock,group->first,top,back) && (t<PongHeatCool || n->ms-s->at>=PongHeatUpMs))s->row++;
    else return s->row;
    s->at=n->ms;
    return s->row;
}

/* How hot the phone is in macOS's four words (PongThermalLevel.h), by what is left of the clocks that a person notices: those of the big cores and
 * the GPU. 1 from 85 C on, 2 from 90 C or with a case far too warm, 3 above 95 C, where the hardware begins to act. Without a reading: normal. */
static inline unsigned pong_heat_pressure(const struct pong_heat_now *n) {
    unsigned least=pong_heat_skin_share(n->skin,n->start);
    for(unsigned g=PongHeatA710;g<=PongHeatGpu;g++) {
        const unsigned share=n->known[g]?pong_heat_share(n->tenths[g],pong_heat_group[g].least):1000;
        if(share<least)least=share;
    }
    return least==1000?0:least>750?1:least>=500?2:3;
}

/* The two controllers, as they were read. Seen from here a controller that has stopped measuring looks like a good one, but its
 * words never change again. */
struct pong_heat_seen { int last[PongTsensControllers][PongTsensSensors]; unsigned same[PongTsensControllers]; };
static inline void pong_heat_sort(struct pong_heat_seen *seen,const struct pong_tsens_now now[PongTsensControllers],int add,struct pong_heat_now *n) {
    bool good[PongTsensControllers][PongTsensSensors];
    for(unsigned c=0;c<PongTsensControllers;c++) {
        bool same=true;
        for(unsigned i=0;i<PongTsensSensors;i++) {
            if(now[c].tenths[i]!=seen->last[c][i])same=false;
            seen->last[c][i]=now[c].tenths[i];
        }
        seen->same[c]=same?seen->same[c]+1:0;
        for(unsigned i=0;i<PongTsensSensors;i++)
            good[c][i]=(now[c].valid>>i&1) && seen->same[c]<PongHeatSame && now[c].tenths[i]>-400 && now[c].tenths[i]<1500;
    }
    for(unsigned g=0;g<PongHeatGroups;g++) {
        n->known[g]=false;
        n->tenths[g]=0;
        for(unsigned c=0;c<PongTsensControllers;c++)
            for(unsigned i=0;i<PongTsensSensors;i++)
                if((pong_heat_group[g].sensors[c]>>i&1) && good[c][i] && (!n->known[g] || now[c].tenths[i]+add>n->tenths[g])) {
                    n->tenths[g]=now[c].tenths[i]+add;
                    n->known[g]=true;
                }
        // Memory at 90 C slows the big cores like 85 C of their own
        const int ddr=now[1].tenths[PongHeatDdr]+add-50;
        if(pong_heat_group[g].ddr && n->known[g] && good[1][PongHeatDdr] && ddr>n->tenths[g])n->tenths[g]=ddr;
    }
}

/* The case has no sensor that we can read. In its place: the two always-on sensors, far from the cores, over some four minutes.
 * They run warmer than the case, and by how much is a guess until somebody measures it. In millionths of a degree. */
enum { PongHeatSkinMs=240000 };
static inline void pong_heat_skin(int64_t *skin,int tenths,uint64_t ms) {
    const int64_t to=(int64_t)tenths*100000;
    if(ms>PongHeatSkinMs)ms=PongHeatSkinMs;
    *skin+=(to-*skin)*(int64_t)ms/PongHeatSkinMs;
}
/* How long to wait for the next reading, in ms. By temperature, not by load: what counts is how far away the limit is. One
 * reading is one row, so this also sets how fast the clock comes down when a phone with everything flat out runs into the limit. */
static inline unsigned pong_heat_wait(const struct pong_heat_now *n,bool limited) {
    int hottest=0;
    for(unsigned g=0;g<PongHeatGroups;g++) {
        if(!n->known[g])limited=true;
        else if(n->tenths[g]>hottest)hottest=n->tenths[g];
    }
    return hottest>=PongHeatSafe?100:hottest>=PongHeatStart?250:hottest>=600 || limited?500:2000;
}
#endif
