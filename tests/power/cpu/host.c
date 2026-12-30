/* PongTemps.h and PongCpuPolicy.h alone. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "PongTemps.h"
#include "PongCpuPolicy.h"

/* The clocks of this phone's tables (pmos/kernel-7.3 sm8475.dtsi, "exactly the LUT frequencies"), in MHz. */
static const double clocks[PongCpuDomains][24]={
    {300,441.6,556.8,691.2,806.4,940.8,1056,1132.8,1228.8,1324.8,1440,1555.2,1670.4,1804.8},
    {633.6,768,883.2,998.4,1113.6,1209.6,1324.8,1440,1555.2,1651.2,1766.4,1881.6,1996.8,2112,2227.2,2342.4,2496},
    {787.2,921.6,1036.8,1171.2,1286.4,1401.6,1536,1651.2,1766.4,1881.6,1996.8,2131.2,2246.4,2361.6,2476.8,2592,2707.2,2822.4,2918.4,2995.2},
};
static const unsigned rows[PongCpuDomains]={14,17,20};
static uint32_t word(double mhz,unsigned cores) {return mhz==300?cores<<16:1u<<30|cores<<16|(uint32_t)(mhz/19.2+.5);}
/* As the hardware shows it: the last row repeats to the end of the table. turbo: one extra row above. */
static void lut(uint32_t *freq,uint32_t *volt,unsigned d,unsigned turbo) {
    unsigned n=0;
    for(;n<rows[d];n++) {freq[n]=word(clocks[d][n],pong_cpu_domain[d].cores+1);volt[n]=0xabc000|(500+20*n);}
    if(turbo) {freq[n]=1u<<30|1u<<16|turbo;volt[n]=1000;n++;}
    for(;n<PongCpuRows;n++) {freq[n]=freq[n-1];volt[n]=volt[n-1];}
}

static void temps(void) {
    int t;
    assert(pong_tsens_tenths(0x167)==359 && pong_tsens_tenths(0xfff)==-1 && pong_tsens_tenths(0x800)==-2048 && pong_tsens_tenths(0xfffff7ff)==2047);
    const uint32_t valid[3]={0x100,PongTsensValid|0x12c},stable[3]={5,0x12d,0x12d},first[3]={9,9,12},none[3]={1,2,3},frost[3]={PongTsensValid|0xff6};
    assert(!strcmp(pong_tsens_pick(valid,2,&t),"valid") && t==300);
    assert(!strcmp(pong_tsens_pick(stable,3,&t),"stable") && t==301);
    assert(!strcmp(pong_tsens_pick(first,3,&t),"stable") && t==9);
    assert(!strcmp(pong_tsens_pick(none,3,&t),"none") && t==0);
    assert(!strcmp(pong_tsens_pick(none,1,&t),"none") && t==0);
    assert(!strcmp(pong_tsens_pick(frost,1,&t),"valid") && t==-10);
    assert(pong_tsens_enabled(1u<<3|1,0) && !pong_tsens_enabled(1u<<3,0) && pong_tsens_enabled(1u<<18|1,15) && !pong_tsens_enabled(1u<<18|1,14));
    for(unsigned c=0;c<PongTsensControllers;c++)for(unsigned s=0;s<PongTsensSensors;s++)assert(pong_tsens[c].sensor[s].zone && pong_tsens[c].sensor[s].part);
    /* What the driver loads: SROT +0, +4 and TM 0xa0..0xdf, nothing else. */
    assert(PongTsensStatus+4*PongTsensSensors==0xe0);
}

/* No domain, no offset, read or write, leads to 0x17d90000..0x17d90fff, or out of the domain's own block. */
static void addresses(void) {
    unsigned loads=0,stores=0;
    for(unsigned d=0;d<8;d++)for(uint64_t o=0;o<0x100000000ull;o+=(o<0x20000 || o>=0xfffe0000)?1:4093)for(int w=0;w<2;w++) {
        const uint32_t p=pong_epss_phys(d,(uint32_t)o,w);
        if(!p)continue;
        assert(d<PongCpuDomains && !(p&3) && p>=0x17d91000 && p>>12==0x17d91+d);
        if(w) {assert((p&0xfff)>=0x320 && (p&0xfff)<0x330);stores++;} else loads++;
    }
    assert(loads==3*(3+2*PongCpuRows+4) && stores==3*4);
}

static void tables(struct pong_cpu_table *t) {
    uint32_t f[PongCpuRows],v[PongCpuRows];
    struct pong_cpu_table x;
    for(unsigned d=0;d<PongCpuDomains;d++) {
        lut(f,v,d,0);
        assert(pong_cpu_parse(&t[d],f,v,pong_cpu_domain[d].cap_khz));
        assert(t[d].rows==rows[d] && t[d].top==rows[d]-1 && t[d].khz[t[d].top]==pong_cpu_domain[d].cap_khz);
        for(unsigned i=0;i<rows[d];i++)assert(t[d].khz[i]==(uint32_t)(clocks[d][i]*1000+.5) && t[d].mv[i]==500+20*i);
        lut(f,v,d,170);     // a turbo row at the end is in the table and never the top
        assert(pong_cpu_parse(&x,f,v,pong_cpu_domain[d].cap_khz) && x.rows==rows[d]+1 && x.top==rows[d]-1);
        assert(pong_cpu_parse(&x,f,v,5000000) && x.top==rows[d]-1);
        lut(f,v,d,0);       // and neither is a regular row above the cap
        assert(pong_cpu_parse(&x,f,v,pong_cpu_domain[d].cap_khz-1) && x.top==rows[d]-2);
        f[3]|=0;f[4]=(f[4]&~0x70000u)|1u<<16;   // turbo in the middle
        assert(!pong_cpu_parse(&x,f,v,pong_cpu_domain[d].cap_khz));
        lut(f,v,d,0);f[5]=f[2];                 // falls
        assert(!pong_cpu_parse(&x,f,v,pong_cpu_domain[d].cap_khz));
    }
    memset(f,0,sizeof f);assert(!pong_cpu_parse(&x,f,v,3000000));        // a block that reads as zeros: 300 MHz twice, one row
    memset(f,0xff,sizeof f);assert(!pong_cpu_parse(&x,f,v,3000000));     // or as ones
    for(unsigned i=0;i<PongCpuRows;i++)f[i]=1u<<30|2u<<16|(20+i);        // no end
    assert(!pong_cpu_parse(&x,f,v,3000000));
    for(unsigned i=0;i<PongCpuRows;i++)f[i]=1u<<30|1u<<16|(i<9?40+i:49); // nothing but turbo
    assert(!pong_cpu_parse(&x,f,v,3000000));
}

/* The policy against a load given in MHz of work. Every step also checks what must always hold. */
struct sim { struct pong_cpu_state s;const struct pong_cpu_table *t;unsigned cap;struct pong_cpu_rule r;uint64_t us;unsigned changes; };
static unsigned run(struct sim *m,unsigned ms,unsigned window,double mhz,bool touch,bool frames,bool dark) {
    for(unsigned at=0;at<ms;at+=window) {
        double full=m->t->khz[m->s.level]/1000.,busy=mhz/full;
        const unsigned before=m->s.level;
        m->us+=window*1000;
        const struct pong_cpu_now n={.us=m->us,.busy=busy>1?1000:(unsigned)(busy*1000),.touch=touch,.frames=frames,.dark=dark};
        const unsigned to=pong_cpu_next(&m->s,m->t,m->cap,&m->r,&n);
        assert(to==m->s.level && to<=m->cap && (!touch || to==m->cap) && (n.busy<850 || to>=m->cap));
        if(frames && !dark)assert(m->t->khz[to]*100ull>=m->t->khz[m->cap]*(uint64_t)m->r.frames || to==m->cap);
        m->changes+=to!=before;
    }
    return m->t->khz[m->s.level]/1000;
}
static struct sim start(const struct pong_cpu_table *t,unsigned cap) {return (struct sim){.s={.level=cap},.t=t,.cap=cap,.r=pong_cpu_default,.us=1000000};}

static void policy(const struct pong_cpu_table *t) {
    for(unsigned d=0;d<PongCpuDomains;d++) {
        struct sim m=start(&t[d],t[d].top);
        const unsigned top=t[d].khz[t[d].top]/1000;
        assert(run(&m,192,8,0,0,0,0)<=top);                     // still up: it falls slowly
        const unsigned idle=run(&m,300,8,0,0,0,0);
        assert(idle*100>=top*35 && idle<top/2);                 // rests at the idle floor
        assert(m.changes==1);
        assert(run(&m,8,8,0,1,0,0)==top);                       // a finger: full clock in the first window
        m.changes=0;
        assert(run(&m,2000,50,top*.1,1,0,0)==top && !m.changes);// and all through a drag, whatever the load
        run(&m,600,8,0,0,0,0);
        assert(run(&m,8,8,top*2,0,0,0)==top);                   // a full core: the top at once
        run(&m,600,8,0,0,0,0);
        const unsigned half=run(&m,600,8,top*.45,0,0,0);        // steady work fills 60 percent at most, and the clock is no higher
        assert(top*.45/half<=.605 && half<top*.85);
        m.changes=0;run(&m,3000,8,top*.45,0,0,0);assert(!m.changes);
        const unsigned moving=run(&m,600,8,top*.1,0,1,0);
        assert((moving+1)*100>=top*75 && moving<top);      // whole MHz here
        assert(run(&m,900,100,0,0,0,1)==t[d].khz[0]/1000);      // screen off: the lowest row
        assert(run(&m,100,100,top*3,0,0,1)==top);
        /* Work of 8 ms in every 40 ms: the clock stays up between the bursts instead of hunting. */
        run(&m,400,8,0,0,0,0);
        run(&m,400,8,top*.2,0,0,0);
        for(unsigned i=0;i<3;i++) {run(&m,8,8,top*.5,0,0,0);run(&m,32,8,0,0,0,0);}
        m.changes=0;
        for(unsigned i=0;i<25;i++) {run(&m,8,8,top*.5,0,0,0);run(&m,32,8,0,0,0,0);}
        assert(m.changes<=5);
        /* The firmware's level as cap: never above it. */
        m=start(&t[d],t[d].top-3);
        assert(run(&m,100,8,9999,1,1,0)==t[d].khz[t[d].top-3]/1000);
        /* A start above the cap (a firmware that asked for turbo) comes down to it. */
        m.s.level=t[d].top;
        assert(run(&m,8,8,9999,1,1,0)==t[d].khz[t[d].top-3]/1000);
        /* Odd settings: no floors, no hold, hardest fill. */
        m=start(&t[d],t[d].top);
        m.r=(struct pong_cpu_rule){.fill=90,.hold=0,.touch=0,.frames=0,.idle=0};
        assert(run(&m,8,8,0,0,1,0)==t[d].khz[0]/1000);
        m.r.idle=100;
        assert(run(&m,8,8,0,0,0,0)==top);
    }
}
static void screen(void) {
    struct pong_cpu_screen s={.seen=7};
    uint64_t us=1000000;
    assert(!pong_cpu_moving(&s,us,7));
    for(unsigned i=0;i<20;i++) {us+=500000;assert(!pong_cpu_moving(&s,us,8+i));} // a cursor that blinks
    us+=16000;assert(pong_cpu_moving(&s,us,28));                                  // two frames close together
    us+=299000;assert(pong_cpu_moving(&s,us,28));
    us+=1000;assert(!pong_cpu_moving(&s,us,28));
    s=(struct pong_cpu_screen){.seen=0xffffffff};                                 // the counter may wrap
    us+=8000;assert(!pong_cpu_moving(&s,us,0));
    us+=8000;assert(pong_cpu_moving(&s,us,1));
}
/* Frames of so many ms for so long: is it a film at the end? */
static bool shows(struct pong_cpu_screen *s,uint64_t *us,uint32_t *frames,unsigned every_us,unsigned ms,unsigned window,uint64_t since_touch) {
    bool film=false;
    for(uint64_t end=*us+ms*1000ull,next=*us+every_us;*us<end;) {
        *us+=window*1000;
        while(every_us && next<=*us) {++*frames;next+=every_us;}
        film=pong_cpu_film(s,*us,pong_cpu_moving(s,*us,*frames),since_touch);
    }
    return film;
}
static void film(const struct pong_cpu_table *t) {
    static const struct { unsigned every;bool film; } rate[]={{41708,1},{40000,1},{33333,1},{20000,1},{16667,1},{16000,1},{11111,0},{8333,0}};
    for(unsigned i=0;i<sizeof rate/sizeof *rate;i++)
        for(unsigned window=8;window<=PongFilmMs;window*=2) {
            struct pong_cpu_screen s={.seen=0xfffffff0};        // the counter may wrap
            uint64_t us=5000000;
            uint32_t frames=0xfffffff0;
            assert(!shows(&s,&us,&frames,0,1000,window,UINT64_MAX));
            assert(!shows(&s,&us,&frames,rate[i].every,128,window,UINT64_MAX));     // the start of any motion is fast
            assert(shows(&s,&us,&frames,rate[i].every,900,window,UINT64_MAX)==rate[i].film);
            assert(!shows(&s,&us,&frames,rate[i].every,900,window,PongFilmTouchMs-1));
            assert(shows(&s,&us,&frames,rate[i].every,100,window,PongFilmTouchMs)==rate[i].film);
            assert(!shows(&s,&us,&frames,8333,400,window,UINT64_MAX));              // something fast begins during it
            assert(!shows(&s,&us,&frames,0,400,window,UINT64_MAX));                 // it ends
        }
    for(unsigned d=0;d<PongCpuDomains;d++) {
        const unsigned top=t[d].khz[t[d].top]/1000;
        /* 4 ms of work at full clock in every frame of a 60 Hz film. */
        struct sim m=start(&t[d],t[d].top);
        for(unsigned i=0;i<50;i++) {run(&m,8,8,top*.5,0,1,0);run(&m,8,8,0,0,1,0);}
        assert(t[d].khz[m.s.level]/1000*100>=top*83);           // seen in 8 ms windows it wants nearly everything
        struct pong_cpu_now n={.frames=1,.film=1};
        for(unsigned i=0;i<50;i++) {
            m.us+=PongFilmMs*1000;n.us=m.us;n.busy=(unsigned)(250.*top*1000/t[d].khz[m.s.level]);
            pong_cpu_next(&m.s,&t[d],m.cap,&m.r,&n);
        }
        const double clock=t[d].khz[m.s.level]/1000.,ms=4.*top/clock;
        assert(clock<top*.72 && ms<=6.8);                       // less, and still done within one tick of 120 Hz
        n.busy=900;m.us+=PongFilmMs*1000;n.us=m.us;
        assert(pong_cpu_next(&m.s,&t[d],m.cap,&m.r,&n)==t[d].top);      // a full core is a full core
        m.r.film=0;n.busy=100;                                          // switched off: the floor of any motion
        for(unsigned i=0;i<50;i++) {m.us+=PongFilmMs*1000;n.us=m.us;pong_cpu_next(&m.s,&t[d],m.cap,&m.r,&n);}
        assert((t[d].khz[m.s.level]/1000+1)*100>=top*75);
    }
}
static void busy(void) {
    assert(pong_cpu_busy(1000,500,1500)==0 && pong_cpu_busy(1000,500,500)==1000 && pong_cpu_busy(1000,500,750)==750);
    assert(pong_cpu_busy(1000,500,499)==1000 && pong_cpu_busy(1000,500,9999)==0 && pong_cpu_busy(0,1,1)==1000);
    assert(pong_cpu_busy(1000,100,(uint64_t)-300)==1000 && pong_cpu_busy(1000,(uint64_t)-300,200)==500);  // more waiting for the flash than idle time
    assert(pong_cpu_busy(24000000ull*3600*24*30,0,24000000ull*3600*24*15)==500);  // a month of sleep does not overflow
}
int main(void) {
    struct pong_cpu_table t[PongCpuDomains];
    temps();addresses();tables(t);policy(t);screen();film(t);busy();
    puts("power host tests: ok");
}
