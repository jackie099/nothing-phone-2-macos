/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Memory votes: the arithmetic of Linux's bcm-voter.c, the levels, which of them the CPU needs, and the registers that may be
 * touched. Numbers only, no hardware and no kernel calls here, so that tests/power can run all of it on the Mac. */
#ifndef PONG_MEM_POLICY_H
#define PONG_MEM_POLICY_H
#include "PongCpuPolicy.h"
#include "PongMemVote.h"

/* The path CPU -> last level cache (SH0) -> DRAM (MC0), and ACV, which goes with every DRAM vote. Address, unit, width and
 * clock domain come from cmd-db. What Linux knows by heart (sm8450.c) is the shape of the two nodes and the ACV bit. */
enum { PongMemSh0,PongMemMc0,PongMemAcv,PongMemBcms };
struct pong_mem_bcm { uint32_t address,unit; uint16_t width; uint8_t vcd; };
static const struct { uint32_t bytes,channels,top; } pong_mem_node[2]={
    [PongMemSh0]={16,4,1066000*16},     // qns_llcc; the fastest cache clock of the stock table, Linux's vote for the X2 at 2.7 GHz
    [PongMemMc0]={4,4,13085937},        // ebi; the last row of PongAdrenoDdrBandwidth, the most that the GPU asks for
};
enum { PongMemAcvOn=8,PongMemFloor=1761718 };       // Floor: the row that the GPU holds even when it is idle

/* A vote (soc/qcom/tcs.h): bit 30 commit, bit 29 valid, average in 27:14, peak in 13:0. Kept without the commit bit here. */
#define PONG_MEM_COMMIT 0x40000000u
#define PONG_MEM_VALID 0x20000000u
#define PONG_MEM_MOST 0x3fffu
static inline uint32_t pong_mem_word(uint32_t average,uint32_t peak) {
    return (average|peak?PONG_MEM_VALID:0)|average<<14|peak;
}
static inline uint32_t pong_mem_average(uint32_t word) {return word>>14&PONG_MEM_MOST;}
static inline uint32_t pong_mem_peak(uint32_t word) {return word&PONG_MEM_MOST;}
/* kB/s over a node of so many bytes in the units of the BCM: bcm_aggregate(), where a vote never rounds to nothing. */
static inline uint32_t pong_mem_units(const struct pong_mem_bcm *b,uint64_t kbps,uint32_t bytes) {
    if(!kbps)return 0;
    uint64_t v=kbps*b->width/bytes;
    v=(v?v:1)*1000/b->unit;
    return v>PONG_MEM_MOST?PONG_MEM_MOST:v?(uint32_t)v:1;
}

struct pong_mem_want { uint32_t average,cache,dram; };      // kB/s
/* The stock pairs of cache and DRAM clock, as our Linux votes them for the CPU clocks (sm8475.dtsi). Level 1 is the slowest
 * step of both, where they are anyway: the policy never asks for it, it is there for the first test. */
enum { PongMemLevels=7 };
static const struct pong_mem_want pong_mem_level[PongMemLevels]={
    {0,0,0},
    {0,300000*16,547000*4},{0,466000*16,768000*4},{0,600000*16,1555000*4},
    {0,806000*16,2092000*4},{0,933000*16,2736000*4},{0,1066000*16,3196000*4},
};
/* Sum of the averages, highest of the peaks, and never less than base, the vote that was in force before us. */
static inline void pong_mem_aggregate(const struct pong_mem_bcm bcm[PongMemBcms],const struct pong_mem_want want[PongMemClients],
    const uint32_t base[PongMemBcms],uint32_t word[PongMemBcms]) {
    uint64_t average=0;
    uint32_t peak[2]={0,0};
    for(unsigned c=0;c<PongMemClients;c++) {
        average+=want[c].average;
        if(want[c].cache>peak[PongMemSh0])peak[PongMemSh0]=want[c].cache;
        if(want[c].dram>peak[PongMemMc0])peak[PongMemMc0]=want[c].dram;
    }
    for(unsigned i=0;i<2;i++) {
        const uint32_t bytes=pong_mem_node[i].bytes,top=pong_mem_units(&bcm[i],pong_mem_node[i].top,bytes);
        uint32_t x=pong_mem_units(&bcm[i],average,bytes*pong_mem_node[i].channels),y=pong_mem_units(&bcm[i],peak[i],bytes);
        if(x>top)x=top;
        if(y>top)y=top;
        if(x<pong_mem_average(base[i]))x=pong_mem_average(base[i]);
        if(y<pong_mem_peak(base[i]))y=pong_mem_peak(base[i]);
        word[i]=pong_mem_word(x,y);
    }
    word[PongMemAcv]=average || peak[0] || peak[1]?
        pong_mem_word(pong_mem_average(base[PongMemAcv]),pong_mem_peak(base[PongMemAcv])|PongMemAcvOn):base[PongMemAcv];
}
/* As tcs_list_gen(): by clock domain, lowest first, and the last word of each domain commits it. */
static inline void pong_mem_commands(const struct pong_mem_bcm bcm[PongMemBcms],const uint32_t word[PongMemBcms],
    uint32_t address[PongMemBcms],uint32_t data[PongMemBcms]) {
    unsigned order[PongMemBcms]={0,1,2};
    for(unsigned i=1;i<PongMemBcms;i++)
        for(unsigned j=i;j && bcm[order[j]].vcd<bcm[order[j-1]].vcd;j--) {const unsigned o=order[j];order[j]=order[j-1];order[j-1]=o;}
    for(unsigned i=0;i<PongMemBcms;i++) {
        const bool last=i+1==PongMemBcms || bcm[order[i]].vcd!=bcm[order[i+1]].vcd;
        address[i]=bcm[order[i]].address;
        data[i]=word[order[i]]|(last?PONG_MEM_COMMIT:0);
    }
}

/* Which level the CPU needs. Linux ties the vote to the clock of each cluster and picks that clock so that the load fills
 * 80 % of it. This is the same rule without the detour, so it also works at a fixed clock: the highest CPU clock (kHz) of
 * sm8475.dtsi at each level. */
static const uint32_t pong_mem_clock[PongCpuDomains][PongMemLevels-1]={
    {0,1132800,1440000,UINT32_MAX},                         // A510
    {0,883200,1113600,1324800,1881600,2342400},             // A710
    {0,787200,1036800,1286400,1881600,2592000},             // X2
};
static inline unsigned pong_mem_need(unsigned d,uint32_t khz,unsigned busy) {
    const uint64_t clock=(uint64_t)khz*busy/800;            // busy in permille
    unsigned level=1;
    while(level<PongMemLevels-1 && clock>pong_mem_clock[d][level])level++;
    return level>1?level:0;
}
struct pong_mem_rule {
    unsigned hold;      // ms without need before the level comes down
    unsigned touch;     // lowest level with a finger on the glass and for a second after it
    unsigned frames;    // lowest level while the screen moves without a finger
    unsigned film;      // 1: not for a film, pong_cpu_film()
};
static const struct pong_mem_rule pong_mem_default={.hold=200,.touch=5,.frames=4,.film=1};
struct pong_mem_now { uint64_t us; unsigned need; bool touch,frames,dark; unsigned hot; };  // hot: levels a warm phone has to do without
struct pong_mem_state { unsigned level,below; uint64_t peak; };     // as pong_cpu_state
/* Up at once, down after `hold` ms to what the busiest window since then needed, off at once with the panel. */
static inline unsigned pong_mem_next(struct pong_mem_state *s,const struct pong_mem_rule *r,const struct pong_mem_now *n) {
    unsigned to=n->need;
    if(n->touch && to<r->touch)to=r->touch;
    if(n->frames && to<r->frames)to=r->frames;
    if(n->dark)to=0;
    const unsigned cap=PongMemLevels-1-n->hot;
    if(to>cap)to=cap;
    if(s->level>cap)s->level=cap;
    if(s->below>cap)s->below=cap;
    if(to>=s->level || n->dark) {s->peak=n->us;s->below=0;return s->level=to;}
    if(to>s->below)s->below=to;
    if(n->us-s->peak<(uint64_t)r->hold*1000)return s->level;
    to=s->below;
    s->below=0;
    s->peak=n->us;
    return s->level=to;
}

/* The apps processor's voting block (RSC, DRV2, rpmh-rsc.c version 2.7), and only its active slots 0 to 2: 3 to 7 belong to
 * sleep and wake and have no name here. A slot has room for 16 commands. The driver uses the first three of them. */
enum {
    PongRscPhys=0x17a20000,PongRscSize=0x4000,PongRscVersion=0,PongRscCaps=0xc,
    PongRscIrq=0xd00,PongRscPending=0xd04,PongRscAck=0xd08,PongRscSlots=3,PongRscCommands=16,
    PongTcsWait=0x10,PongTcsControl=0x14,PongTcsIdle=0x18,PongTcsEnable=0x1c,
    PongTcsMessage=0x30,PongTcsAddress=0x34,PongTcsData=0x38,PongTcsStatus=0x3c,PongTcsAnswer=0x40,
};
static inline uint32_t pong_tcs(unsigned slot,uint32_t reg) {return PongRscIrq+0x2a0*slot+reg;}
static inline uint32_t pong_tcs_command(unsigned slot,unsigned n,uint32_t reg) {return pong_tcs(slot,reg)+20*n;}
static inline bool pong_mem_register(uint32_t at,bool write) {
    if(at==PongRscIrq)return true;
    if(at==PongRscAck)return write;
    if(at==PongRscVersion || at==PongRscCaps || at==PongRscPending)return !write;
    for(unsigned slot=0;slot<PongRscSlots;slot++) {
        if(at==pong_tcs(slot,PongTcsWait) || at==pong_tcs(slot,PongTcsControl) || at==pong_tcs(slot,PongTcsEnable))return true;
        if(at==pong_tcs(slot,PongTcsIdle))return !write;
        for(unsigned n=0;n<PongRscCommands;n++) {
            const uint32_t reg=at-pong_tcs_command(slot,n,0);
            if(reg==PongTcsMessage || reg==PongTcsAddress || reg==PongTcsData)return !write || n<PongMemBcms;
            if(reg==PongTcsStatus || reg==PongTcsAnswer)return !write;
        }
    }
    return false;
}
#endif
