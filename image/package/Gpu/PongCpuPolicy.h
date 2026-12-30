/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * CPU clock of the three EPSS domains: the fused table, and which of its rows to ask for. Numbers only, no hardware and no
 * kernel calls here, so that tests/power can run all of it on the Mac. */
#ifndef PONG_CPU_POLICY_H
#define PONG_CPU_POLICY_H
#include <stdbool.h>
#include <stdint.h>

/* A domain owns one 4 KB block. The block below the first one belongs to the L3 cache clock, and a load from it resets the
 * phone: there is no name for it here, and pong_epss_phys() below is the only way from a domain and an offset to an address. */
enum { PongCpuDomains=3,PongCpuRows=40,PongCpuCores=4 };
enum {
    PongEpssEnable=0x000,PongEpssState=0x020,PongEpssDcvs=0x0b0,PongEpssFreq=0x100,PongEpssVolt=0x200,PongEpssPerf=0x320,
    PongEpssSize=0x1000,
};
static const struct pong_cpu_domain {
    const char *name;
    uint32_t phys,first,cores;  // The CPUs first ... first+cores-1 share this clock (qcom,freq-domain in the stock device tree)
    uint32_t cap_khz;           // The highest clock Linux uses on this phone
} pong_cpu_domain[PongCpuDomains]={
    {"A510",0x17d91000,0,4,1804800},
    {"A710",0x17d92000,4,3,2496000},
    {"X2",  0x17d93000,7,1,2995200},
};
/* The registers the driver reads, and the one it writes. 0: no such address. */
static inline uint32_t pong_epss_phys(unsigned d,uint32_t offset,bool write) {
    const bool table=(offset>=PongEpssFreq && offset<PongEpssFreq+4*PongCpuRows) || (offset>=PongEpssVolt && offset<PongEpssVolt+4*PongCpuRows);
    const bool perf=offset>=PongEpssPerf && offset<PongEpssPerf+4*PongCpuCores;
    if(d>=PongCpuDomains || (offset&3))return 0;
    if(write?!perf:!(perf || table || offset==PongEpssEnable || offset==PongEpssState || offset==PongEpssDcvs))return 0;
    return pong_cpu_domain[d].phys+offset;
}

/* The hardware's own table. It picks the voltage for a row itself; software only ever names a row. */
struct pong_cpu_table {
    unsigned rows,top;          // top: the highest row that is not turbo and not above cap_khz
    uint32_t khz[PongCpuRows];
    uint16_t mv[PongCpuRows];   // For the report only
};
/* A row's clock is a multiple of the 19.2 MHz crystal, or 300 MHz from GPLL0 where the source field is 0. */
static inline uint32_t pong_cpu_row_khz(uint32_t row) {
    return row>>30?(row&0xff)*19200:300000;
}
static inline bool pong_cpu_row_turbo(uint32_t row) {return (row>>16&7)==1;}
/* The table ends where a clock repeats. Anything but clocks that rise from row to row, with the turbo rows at the end, is
 * not the table this code knows: false, and nothing is ever written. */
static inline bool pong_cpu_parse(struct pong_cpu_table *t,const uint32_t *freq,const uint32_t *volt,uint32_t cap_khz) {
    bool turbo=false;
    *t=(struct pong_cpu_table){0};
    for(unsigned i=0;i<PongCpuRows;i++) {
        const uint32_t khz=pong_cpu_row_khz(freq[i]);
        if(i && khz==t->khz[i-1])break;
        if(khz<300000 || khz>4000000 || (i && khz<t->khz[i-1]))return false;
        if(pong_cpu_row_turbo(freq[i]))turbo=true;
        else if(turbo)return false;
        else if(khz<=cap_khz)t->top=i;
        t->khz[i]=khz;
        t->mv[i]=(uint16_t)(volt[i]&0xfff);
        t->rows=i+1;
    }
    return t->rows>=2 && t->rows<PongCpuRows && t->top>=1;
}
/* The lowest row that is at least this fast, or cap. */
static inline unsigned pong_cpu_row(const struct pong_cpu_table *t,uint64_t khz,unsigned cap) {
    unsigned row=0;
    while(row<cap && t->khz[row]<khz)row++;
    return row;
}

/* Percent of the cap's clock, or of the time, or ms. The sysctls of PongCpuFreq.c change them live. */
struct pong_cpu_rule {
    unsigned fill;      // how full the busiest core may be
    unsigned hold;      // ms without need before the clock comes down
    unsigned touch;     // ms that the full clock outlasts the last touch report
    unsigned frames;    // lowest clock while the screen moves without a finger, percent
    unsigned idle;      // lowest clock while the screen is on, percent
    unsigned film;      // how full the busiest core may be in the longer windows of a film; 0: a film is like any other motion
};
static const struct pong_cpu_rule pong_cpu_default={.fill=60,.hold=200,.touch=1000,.frames=75,.idle=35,.film=42};

struct pong_cpu_now {
    uint64_t us;        // time of this window's end
    unsigned busy;      // permille of the window that the busiest core of the domain worked
    bool touch,frames,dark;
    bool film;          // calm frames, see pong_cpu_film()
};
struct pong_cpu_state {
    unsigned level;     // the row in force during the window
    unsigned below;     // the highest row that a window needed since the last peak
    uint64_t peak;      // when the present row was last needed
};
/* The row for the next window. Up at once. Down only after `hold` ms in which no window needed the present row, and then to
 * what the busiest of those windows needed: the rule of PongGovernor.h for the GPU. */
static inline unsigned pong_cpu_next(struct pong_cpu_state *s,const struct pong_cpu_table *t,unsigned cap,const struct pong_cpu_rule *r,const struct pong_cpu_now *n) {
    const uint64_t ran=t->khz[s->level];
    if(s->level>cap)s->level=cap;
    unsigned to=cap;    // A finger, or a nearly full window: that says nothing about how much work waits behind it
    if(!n->touch && n->busy<850) {
        const uint64_t top=t->khz[cap];
        const bool film=n->film && r->film;
        uint64_t khz=ran*n->busy/(10*(film?r->film:r->fill));
        const uint64_t floor=n->dark?0:top*(n->frames && !film && r->frames>r->idle?r->frames:r->idle)/100;
        if(khz<floor)khz=floor;
        to=pong_cpu_row(t,khz,cap);
    }
    if(to>=s->level) {s->peak=n->us;s->below=0;return s->level=to;}
    if(to>s->below)s->below=to;
    if(n->us-s->peak<(uint64_t)r->hold*1000)return s->level;
    to=s->below;
    s->below=0;
    s->peak=n->us;
    return s->level=to;
}

/* Is the screen moving? Two windows with new frames within 50 ms say so, for the next 300 ms. A clock that ticks or a cursor
 * that blinks draws single frames and does not count. */
struct pong_cpu_screen { uint32_t seen; uint64_t at,until; uint32_t first; uint64_t from; bool slow; };
static inline bool pong_cpu_moving(struct pong_cpu_screen *s,uint64_t us,uint32_t frames) {
    if(frames!=s->seen) {
        if(s->at && us-s->at<=50000)s->until=us+300000;
        s->seen=frames;
        s->at=us;
    }
    return us<s->until;
}
/* Calm motion, such as a film: at most 75 frames a second, counted over 160 ms and more, and no finger in the last 3 s (what follows a
 * finger wants every frame of the screen). Such a frame has 16 ms and more. Its work is looked at in windows of 32 ms: in one of 8 ms the
 * 5 ms that a program needs for a frame look like a full core, and the clock stood at its highest for a whole film; in one of 16 ms
 * the work of two frames meets now and then. The core may be 42 % full, 7 ms for a frame of 60 Hz: whoever would like to draw 120
 * frames still can, and is seen to be fast then. */
enum { PongFilmMs=32,PongFilmRate=75,PongFilmCountMs=160,PongFilmTouchMs=3000 };
static inline bool pong_cpu_film(struct pong_cpu_screen *s,uint64_t us,bool moving,uint64_t since_touch_ms) {
    const uint64_t took=us-s->from;
    if(!moving) {s->from=us;s->first=s->seen;s->slow=false;}
    else if(took>=PongFilmCountMs*1000) {
        s->slow=(uint64_t)(s->seen-s->first)*1000000<=(uint64_t)PongFilmRate*took;
        s->from=us;
        s->first=s->seen;
    }
    return s->slow && since_touch_ms>=PongFilmTouchMs;
}
/* Permille of the window that a core did not idle. An idle time that ran backwards or outran the window counts as work or as
 * none, never as a huge number. */
static inline unsigned pong_cpu_busy(uint64_t window,uint64_t idle_before,uint64_t idle_now) {
    const int64_t idle=(int64_t)(idle_now-idle_before);
    if(!window || idle<0)return 1000;
    return (uint64_t)idle>=window?0:(unsigned)((window-(uint64_t)idle)*1000/window);
}
#endif
