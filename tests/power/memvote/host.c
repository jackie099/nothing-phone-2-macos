/* PongMemPolicy.h alone: the words against Linux's formula and against the GPU table's code, the policy, the register guard. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "PongAdrenoPower.c"
#include "PongMemPolicy.h"
#include "db.h"
static const struct bcm_facts facts[][3]={
    {{1000000,16,0},{1000000,4,1},{0,0,2}},{{2133000,4,0},{4224000,4,1},{0,0,1}},{{600000,16,3},{762939,4,1},{0,0,0}},
    {{4000000000u,1,0},{1,65535,0},{0,0,0}},{{50000000,16,7},{200000000,4,7},{0,0,2}},
};
// bcm-voter.c of Linux 7.3, bcm_div() and bcm_aggregate(), written down once more
static uint64_t bcm_div(uint64_t num,uint32_t base) {if(num && num<base)return 1;return num/base;}
static uint64_t linux_units(uint64_t kbps,const struct pong_mem_bcm *b,unsigned buswidth,unsigned channels) {
    const uint64_t v=bcm_div(bcm_div(kbps*b->width,buswidth*channels)*1000,b->unit);
    return v>0x3fff?0x3fff:v;
}
static void words(void) {
    for(unsigned f=0;f<sizeof facts/sizeof *facts;f++) {
        PongPowerInputs in=make_db(facts[f]);
        PongPowerTables t;
        const PongPowerResource *r[3]={&in.sh0,&in.mc0,&in.acv};
        struct pong_mem_bcm b[3];
        for(unsigned i=0;i<3;i++)b[i]=(struct pong_mem_bcm){r[i]->address,facts[f][i].unit,facts[f][i].width,facts[f][i].domain};
        assert(!PongAdrenoBuildPowerTables(&in,PongAdrenoBootPowerLevel,&t));
        const uint32_t none[3]={0,0,0};
        for(unsigned row=0;row<12;row++) {      // The words that the GPU's controller already sends for the same bandwidth
            struct pong_mem_want w[PongMemClients]={[PongMemUfs]={0,PongAdrenoDdrBandwidth[row],PongAdrenoDdrBandwidth[row]}};
            uint32_t word[3],address[3],data[3];
            pong_mem_aggregate(b,w,none,word);
            pong_mem_commands(b,word,address,data);
            for(unsigned i=0;i<3;i++)assert(word[i]==(t.bandwidth[31+8*row+i]&~PONG_MEM_COMMIT));
            if(facts[f][0].domain<=facts[f][1].domain && facts[f][1].domain<=facts[f][2].domain)
                for(unsigned i=0;i<3;i++)assert(address[i]==t.bandwidth[23+i] && data[i]==t.bandwidth[31+8*row+i]);
            unsigned commits=0,domains=1;       // Rising domains, one commit each, on the last word
            for(unsigned i=0;i<3;i++) {
                unsigned a=0,n=0;
                while(b[a].address!=address[i])a++;
                if(i<2) {while(b[n].address!=address[i+1])n++;assert(b[a].vcd<=b[n].vcd);domains+=b[a].vcd!=b[n].vcd;}
                assert(!!(data[i]&PONG_MEM_COMMIT)==(i==2 || b[a].vcd!=b[n].vcd));
                commits+=data[i]>>30&1;
            }
            assert(commits==domains);
        }
        for(uint64_t k=1;k<20000000;k=k*3/2+7)for(unsigned i=0;i<2;i++) {
            assert(pong_mem_units(&b[i],k,pong_mem_node[i].bytes)==linux_units(k,&b[i],i?4:16,1));
            assert(pong_mem_units(&b[i],k,pong_mem_node[i].bytes*4)==linux_units(k,&b[i],i?4:16,4));
        }
        // Several clients: averages add up, peaks do not, nothing above the GPU's highest row, nothing below what was there
        const uint32_t top=pong_mem_units(&b[1],PongAdrenoDdrBandwidth[11],4),base[3]={pong_mem_word(3,9),pong_mem_word(0,2),pong_mem_word(0,1)};
        struct pong_mem_want w[PongMemClients]={{0,4000000,3000000},{100000,1,1},{200000,2000000,5000000},{0,0,0}};
        uint32_t word[3];
        pong_mem_aggregate(b,w,none,word);
        assert(pong_mem_peak(word[1])==(linux_units(5000000,&b[1],4,1)<top?linux_units(5000000,&b[1],4,1):top));
        assert(pong_mem_average(word[0])==linux_units(300000,&b[0],16,4) && word[2]==(PONG_MEM_VALID|8));
        w[3]=(struct pong_mem_want){UINT32_MAX,UINT32_MAX,UINT32_MAX};
        pong_mem_aggregate(b,w,none,word);
        assert(pong_mem_peak(word[1])==top && pong_mem_average(word[1])<=top && !(word[0]>>30));
        pong_mem_aggregate(b,w,base,word);
        assert(word[2]==(PONG_MEM_VALID|9));
        memset(w,0,sizeof w);
        pong_mem_aggregate(b,w,base,word);
        assert(!memcmp(word,base,sizeof base));
        w[0].dram=1;pong_mem_aggregate(b,w,base,word);
        assert(word[0]==base[0] && pong_mem_peak(word[1])>=2);
    }
    for(unsigned l=1;l<PongMemLevels;l++)assert(pong_mem_level[l].dram<=PongAdrenoDdrBandwidth[11] && pong_mem_level[l].dram>pong_mem_level[l-1].dram &&
        pong_mem_level[l].cache>pong_mem_level[l-1].cache && pong_mem_level[l].cache<=pong_mem_node[0].top);
    puts("PASS words: Linux's formula, the GPU table's code, clamp, base");
}
static void policy(void) {
    // Idle asks for nothing. A full X2 or A710 core asks for everything, a full A510 for 1555 MHz as in Linux
    for(unsigned d=0;d<3;d++) {
        unsigned last=0;
        for(unsigned busy=0;busy<=1000;busy++) {const unsigned l=pong_mem_need(d,pong_cpu_domain[d].cap_khz,busy);assert(l>=last && l!=1 && l<PongMemLevels);last=l;}
        assert(!pong_mem_need(d,pong_cpu_domain[d].cap_khz,100) && last==(d?6:3));
    }
    // sm8475.dtsi: the X2 at 1881.6 MHz votes 2092 MHz. The load for which schedutil takes that clock is 80 % of it
    assert(pong_mem_need(2,2995200,502)==4 && pong_mem_need(2,2995200,504)==5 && pong_mem_need(2,2995200,693)==6);
    assert(pong_mem_need(2,1171200,800)==3);            // the same at a clock that the governor lowered
    struct pong_mem_rule r=pong_mem_default;
    struct pong_mem_state s={0};
    struct pong_mem_now n={.us=1000000};
    assert(!pong_mem_next(&s,&r,&n));
    n.need=6;n.us+=8000;assert(pong_mem_next(&s,&r,&n)==6);
    for(unsigned ms=0;ms<200;ms+=8) {n.need=ms==80?3:0;n.us+=8000;assert(pong_mem_next(&s,&r,&n)==(ms+8<200?6u:3u));}
    n.need=0;for(unsigned ms=0;ms<208;ms+=8) {n.us+=8000;pong_mem_next(&s,&r,&n);}
    assert(!s.level);
    n.touch=true;assert(pong_mem_next(&s,&r,&n)==5);n.need=6;assert(pong_mem_next(&s,&r,&n)==6);
    n.dark=true;assert(!pong_mem_next(&s,&r,&n));       // at once, whatever runs
    n=(struct pong_mem_now){.us=n.us,.frames=true};assert(pong_mem_next(&s,&r,&n)==4);
    // A hot phone: the level comes down at once, whoever asks, and is back at once
    n=(struct pong_mem_now){.us=n.us,.need=6,.touch=true};assert(pong_mem_next(&s,&r,&n)==6);
    n.hot=1;assert(pong_mem_next(&s,&r,&n)==5);n.hot=2;assert(pong_mem_next(&s,&r,&n)==4);
    n.need=3;n.touch=false;for(unsigned ms=0;ms<=208;ms+=8) {n.us+=8000;assert(pong_mem_next(&s,&r,&n)<=4);}
    assert(s.level==3);n.hot=0;n.touch=true;assert(pong_mem_next(&s,&r,&n)==5);
    puts("PASS policy");
}
static void registers(void) {
    unsigned reads=0,writes=0;
    for(uint32_t at=0;at<0x20000;at++) {
        const bool r=pong_mem_register(at,false),w=pong_mem_register(at,true);
        if(r||w)assert(!(at&3) && at<PongRscSize && (at<0x10 || (at>=0xd00 && at<0xd00+3*0x2a0)));
        reads+=r;writes+=w;
    }
    assert(!pong_mem_register(PongRscAck,false) && !pong_mem_register(PongRscPending,true));
    assert(reads==4+3*(4+16*5) && writes==2+3*(3+9));   // the lists of the README
    puts("PASS registers");
}
int main(void) {words();policy();registers();return 0;}
