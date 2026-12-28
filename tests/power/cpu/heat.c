/* PongHeatPolicy.h on the Mac: the table against the sensors' names, the line, bad readings, and a made-up phone that warms up. */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "PongCpuPolicy.h"
#include "PongHeatPolicy.h"

// The rows of the phone: EPSS tables (times 19.2 MHz, 0 = 300 MHz), GPU levels in MHz, memory levels
static const uint8_t rows[3][20]={{0,23,29,36,42,49,55,59,64,69,75,81,87,94},{33,40,46,52,58,63,69,75,81,86,92,98,104,110,116,122,130},
    {41,48,54,61,67,73,80,86,92,98,104,111,117,123,129,135,141,147,152,156}};
static const uint32_t gpu[]={0,220,285,324,364,439,515,580,645,710,765,815,862,900},mem[]={0,547,768,1555,2092,2736,3196};
static uint32_t clocks[PongHeatGroups][20]; static const unsigned top[PongHeatGroups]={13,16,19,13,6};
static void tables(void) {
    for(unsigned g=0;g<3;g++)for(unsigned i=0;i<=top[g];i++)clocks[g][i]=rows[g][i]?rows[g][i]*19200u:300000;
    memcpy(clocks[PongHeatGpu],gpu,sizeof gpu);memcpy(clocks[PongHeatMem],mem,sizeof mem);
}
static void names(void) {
    static const char *const parts[PongHeatGroups]={"cpu0 cpu1 cpu2 cpu3","cpu4 cpu5 cpu6 cpuss","cpu7 cpuss","gpu","soc ddr"};
    for(unsigned g=0;g<PongHeatGroups;g++)for(unsigned c=0;c<2;c++)for(unsigned i=0;i<16;i++)
        assert(!!strstr(parts[g],pong_tsens[c].sensor[i].part)==(pong_heat_group[g].sensors[c]>>i&1));
    assert(!strcmp(pong_tsens[1].sensor[PongHeatDdr].part,"ddr") && !strcmp(pong_tsens[0].sensor[0].part,"soc") && !strcmp(pong_tsens[1].sensor[0].part,"soc"));
    for(unsigned d=0;d<3;d++)assert(!strcmp(pong_heat_group[d].name,pong_cpu_domain[d].name));
    puts("PASS sensors of each group");
}
static void line(void) {
    assert(pong_heat_share(850,350)==1000 && pong_heat_share(950,350)==500 && pong_heat_share(980,350)==350 && pong_heat_share(1000,350)==350 && !pong_heat_share(1001,350));
    assert(pong_heat_share(-400,350)==1000 && pong_heat_skin_share(650,650)==1000 && pong_heat_skin_share(700,650)==800 && pong_heat_skin_share(2000,650)==600 && pong_heat_skin_share(900,0)==1000);
    for(int t=-400;t<1500;t++)assert(pong_heat_share(t+1,350)<=pong_heat_share(t,350) && pong_heat_skin_share(t+1,650)<=pong_heat_skin_share(t,650));
    for(unsigned g=0;g<PongHeatGroups;g++) {
        const struct pong_heat_group *q=&pong_heat_group[g];
        const uint32_t *k=clocks[g];
        assert(pong_heat_row(k,q->first,top[g],1000)==top[g] && pong_heat_row(k,q->first,top[g],0)==q->first);
        printf("%-5s 95 C: %u of %u, up to 100 C: %u\n",q->name,k[pong_heat_row(k,q->first,top[g],pong_heat_share(950,q->least))],k[top[g]],k[pong_heat_row(k,q->first,top[g],pong_heat_share(1000,q->least))]);
        for(unsigned s=q->least;s<=1000;s++)assert(k[pong_heat_row(k,q->first,top[g],s)]*1000ull>=(uint64_t)k[top[g]]*s);
    }
    const unsigned f=pong_heat_group[PongHeatMem].first;
    assert(pong_heat_row(mem,f,6,pong_heat_share(870,600))==6 && pong_heat_row(mem,f,6,pong_heat_share(885,600))==5 && pong_heat_row(mem,f,6,pong_heat_share(925,600))==4 && pong_heat_row(mem,f,6,0)==4);
    puts("PASS the line");
}
/* Random temperatures, and none: one row at a time, up only once in 2 s and with 3 C to spare, never below 35 percent up to 100 C. */
static void steps(void) {
    for(unsigned g=0;g<PongHeatGroups;g++) {
        struct pong_heat_state s={.row=~0u};
        struct pong_heat_now n={.start=650};
        unsigned was=top[g],hot=0;
        uint64_t changed=0;
        for(int i=0;i<2000000;i++) {
            n.ms+=(unsigned)(rand()%600);
            if(!(rand()%50))n.tenths[g]=rand()%1300;
            if(!(rand()%50))n.known[g]=rand()%4;
            if(!(rand()%500))n.skin=rand()%1000;
            const unsigned row=pong_heat_next(&s,g,clocks[g],top[g],&n);
            assert(row<=top[g] && row>=pong_heat_group[g].first && abs((int)row-(int)was)<=1);
            hot=n.known[g] && n.tenths[g]>1000?hot+1:0;
            if(row<was && !hot)assert(clocks[g][row]*1000ull>=clocks[g][top[g]]*350ull);
            if(row>was)assert(row<=pong_heat_row(clocks[g],pong_heat_group[g].first,top[g],pong_heat_share((n.known[g]?n.tenths[g]:PongHeatSafe)+PongHeatBack,pong_heat_group[g].least)));
            if(row>was)assert((n.known[g] && n.tenths[g]<PongHeatCool) || n.ms-changed>=2000);
            if(row!=was)changed=n.ms;
            was=row;
        }
    }
    puts("PASS one row at a time");
}
static struct pong_tsens_now now[2];
static void fill(int t) {for(int c=0;c<2;c++) {now[c]=(struct pong_tsens_now){.answers=true,.valid=0xffff};for(int i=0;i<16;i++)now[c].tenths[i]=t+rand()%5;}}
static void readings(void) {
    struct pong_heat_seen seen={0}; struct pong_heat_now n={0}; struct pong_heat_state s={.row=~0u};
    fill(500);now[1].tenths[2]=700;now[0].tenths[8]=710;now[0].tenths[12]=720;now[0].tenths[15]=730;now[1].tenths[PongHeatDdr]=740;now[1].tenths[14]=999;now[1].tenths[6]=999;now[1].tenths[11]=999;
    pong_heat_sort(&seen,now,0,&n);
    assert(n.tenths[0]==700 && n.tenths[1]==710 && n.tenths[2]==720 && n.tenths[3]==730 && n.tenths[4]==740);  // camera, cdsp and modem do not count
    pong_heat_sort(&seen,now,300,&n);assert(n.tenths[0]==1000 && n.tenths[4]==1040);
    now[1].tenths[PongHeatDdr]=900;pong_heat_sort(&seen,now,0,&n);
    assert(n.tenths[0]==700 && n.tenths[1]==850 && n.tenths[2]==850 && n.tenths[3]==730);                      // stock: memory at 90 C slows the big cores
    now[0].valid&=~(1u<<12);now[1].tenths[2]=2000;now[1].valid&=~(1u<<PongHeatDdr);pong_heat_sort(&seen,now,0,&n);
    assert(n.known[2] && n.tenths[2]<600 && n.known[0] && n.tenths[0]<600 && n.known[4] && n.tenths[4]<600);  // one bad sensor of several
    // No sensor at all, forgiven three times, then down to about half, and up again when it answers
    fill(500);pong_heat_sort(&seen,now,0,&n);assert(pong_heat_next(&s,2,clocks[2],19,&n)==19);
    for(int i=0;i<60;i++) {
        fill(500);now[0].valid=0;n.ms+=500;pong_heat_sort(&seen,now,0,&n);
        assert(!n.known[2] && !n.known[3] && n.known[0]);
        const unsigned row=pong_heat_next(&s,2,clocks[2],19,&n);
        assert(i<3?row==19:row==(unsigned)(18-(i-3)<6?6:18-(i-3)));
        assert(pong_heat_wait(&n,false)==500);
    }
    assert(clocks[2][s.row]*1000ull>=clocks[2][19]*500ull);
    for(int i=0;i<10;i++) {fill(500);n.ms+=500;pong_heat_sort(&seen,now,0,&n);assert(pong_heat_next(&s,2,clocks[2],19,&n)==7u+(unsigned)i);}
    // A controller that has stopped: good words that never change
    fill(500);
    for(int i=0;i<PongHeatSame+PongHeatMissed+20;i++) {
        for(int k=0;k<16;k++)now[1].tenths[k]=500+rand()%5;
        n.ms+=500;pong_heat_sort(&seen,now,0,&n);
        assert(n.known[0] && n.known[4] && n.known[2]==(seen.same[0]<PongHeatSame));
        pong_heat_next(&s,2,clocks[2],19,&n);
    }
    assert(s.row==6 && !n.known[3]);
    now[0].tenths[3]++;pong_heat_sort(&seen,now,0,&n);assert(n.known[2] && n.known[3]);
    n=(struct pong_heat_now){.known={1,1,1,1,1},.tenths={400,400,599,400,400}};
    assert(pong_heat_wait(&n,false)==2000 && pong_heat_wait(&n,true)==500);n.tenths[3]=600;assert(pong_heat_wait(&n,false)==500);n.tenths[1]=850;assert(pong_heat_wait(&n,false)==250);n.tenths[1]=950;assert(pong_heat_wait(&n,false)==100);
    int64_t skin=30000000;
    for(int i=0;i<480;i++)pong_heat_skin(&skin,800,500);
    assert(skin>61000000 && skin<62000000);pong_heat_skin(&skin,400,~0ull);assert(skin==40000000);
    puts("PASS bad readings");
}

/* A phone. Every block heats its own spot, the chip and the case; the case gives it to the room. Power goes with clock^2.6.
 * The numbers are set so that "map" gives after a minute what the real one showed on 2026-12-22: X2 89, A710 82, soc 78.5 C. */
static double gauss(void) {double s=0;for(int i=0;i<12;i++)s+=rand()/(double)RAND_MAX;return s-6;}
struct run {double power,spot_ms,room,load[PongHeatGroups];unsigned delay,on,secs;};    // delay: age of a reading, 10 ms each
struct out {double most,first,case_c,chip,share[PongHeatGroups];unsigned turns[PongHeatGroups],moves[PongHeatGroups],span[PongHeatGroups];unsigned most_down;};
static struct out phone(const struct run *r) {
    static const double watt[PongHeatGroups]={0.8,3.0,2.8,4.0,1.0},spot_r[PongHeatGroups]={1,2,4.7,1,.5};
    double spot[PongHeatGroups]={0},chip=5,box=8,seen[128][PongHeatGroups],soc[128];
    struct pong_heat_state s[PongHeatGroups]; struct pong_heat_now n={.start=650}; struct out o={0};
    unsigned row[PongHeatGroups],dir[PongHeatGroups]={0},low[PongHeatGroups],high[PongHeatGroups],late=0;
    int64_t skin=0;
    for(unsigned g=0;g<PongHeatGroups;g++) {s[g]=(struct pong_heat_state){.row=row[g]=top[g]};low[g]=top[g];high[g]=0;}
    uint64_t next=0,was=0;
    for(uint64_t ms=0;ms<r->secs*1000ull;ms+=10) {
        double sum=0;
        for(unsigned g=0;g<PongHeatGroups;g++) {
            const double w=r->power*watt[g]*r->load[g]*pow((double)clocks[g][row[g]]/clocks[g][top[g]],2.6);
            sum+=w;spot[g]+=(w*spot_r[g]-spot[g])*10/(r->spot_ms+10);
        }
        chip+=(sum*5.2-chip)*10/10000;box+=(sum*5-box)*10/900000;
        const double all=r->room+box+chip;
        for(unsigned g=0;g<PongHeatGroups;g++){double *m=ms>30000?&o.most:&o.first;if(all+spot[g]>*m)*m=all+spot[g];}
        const unsigned at=ms/10&127,old=ms/10<r->delay?0:(ms/10-r->delay)&127;
        for(unsigned g=0;g<PongHeatGroups;g++)seen[at][g]=all+spot[g];
        soc[at]=all;
        if(ms<next)continue;
        n.ms=ms;
        for(unsigned g=0;g<PongHeatGroups;g++) {n.known[g]=true;n.tenths[g]=(int)((seen[old][g]+0.4*gauss())*10);}
        const int box_like=(int)(soc[old]*10);
        if(!skin)skin=(int64_t)(box_like<500?box_like:500)*100000;else pong_heat_skin(&skin,box_like,ms-was);
        was=ms;
        n.skin=(int)(skin/100000);
        bool limited=false;
        for(unsigned g=0;g<PongHeatGroups;g++) {
            const unsigned to=r->on?pong_heat_next(&s[g],g,clocks[g],top[g],&n):top[g];
            if(to!=row[g]) {
                if(to<row[g] && n.tenths[g]<=1000)assert(clocks[g][to]*1000ull>=clocks[g][top[g]]*350ull);
                if(ms>r->secs*500ull) {o.moves[g]++;const unsigned d=to>row[g]?1:2;if(dir[g] && d!=dir[g])o.turns[g]++;dir[g]=d;}
                row[g]=to;
            }
            if(ms>r->secs*500ull) {if(to<low[g])low[g]=to;if(to>high[g])high[g]=to;o.share[g]+=(double)clocks[g][to]/clocks[g][top[g]];}
            limited|=to<top[g];
        }
        late+=ms>r->secs*500ull;
        next=ms+pong_heat_wait(&n,limited);
    }
    for(unsigned g=0;g<PongHeatGroups;g++) {o.span[g]=high[g]-low[g];o.share[g]/=late;}
    o.case_c=r->room+box;o.chip=skin/1e6;
    return o;
}
static void show(const char *what,const struct run *r) {
    const struct out o=phone(r);
    printf("%-34s hottest %5.1f, %5.1f after 30 s  case %4.1f  estimate %4.1f  clocks %3.0f %3.0f %3.0f %3.0f %3.0f %%  turns per minute %.1f %.1f %.1f %.1f %.1f  rows %u %u %u %u %u\n",what,o.first,o.most,o.case_c,o.chip,
        100*o.share[0],100*o.share[1],100*o.share[2],100*o.share[3],100*o.share[4],o.turns[0]*120./r->secs,o.turns[1]*120./r->secs,o.turns[2]*120./r->secs,
        o.turns[3]*120./r->secs,o.turns[4]*120./r->secs,o.span[0],o.span[1],o.span[2],o.span[3],o.span[4]);
}
static void model(void) {
    show("everything flat out, no limit",&(struct run){1,300,25,{1,1,1,1,1},10,0,1800});
    show("everything flat out",&(struct run){1,300,25,{1,1,1,1,1},10,1,1800});
    show("one thread, X2",&(struct run){1,300,25,{.1,.1,1,.1,.4},10,1,1800});
    show("map, 1 min",&(struct run){1,300,32,{.4,.6,.8,.5,.8},10,1,60});
    show("map, 1 min, no limit",&(struct run){1,300,32,{.4,.6,.8,.5,.8},10,0,60});
    show("map, 20 min",&(struct run){1,300,32,{.4,.6,.8,.5,.8},10,1,1200});
    show("game, 20 min, 35 C outside",&(struct run){1,300,35,{.4,.5,.6,1,.8},10,1,1200});
    show("two times the power",&(struct run){2,300,25,{1,1,1,1,1},10,1,1200});
    double worst=0,hottest=0,early=0; unsigned span=0;
    static const double spots[]={20,100,300,1000,3000};
    static const unsigned ages[]={0,10,50,100};
    for(int p=0;p<8;p++)for(int k=0;k<5;k++)for(unsigned d=0;d<4;d++)for(int l=0;l<3;l++) {
        const struct run r={0.4+0.2*p,spots[k],25+5*l,{1,l?.5:1,1,l==2?.3:1,1},ages[d],1,900};
        const struct out o=phone(&r);
        for(unsigned g=0;g<PongHeatGroups;g++) {
            const double t=o.turns[g]*120./r.secs;
            if(t>worst)worst=t;
            if(o.span[g]>span)span=o.span[g];
        }
        if(o.most>hottest)hottest=o.most;
        if(o.first>early)early=o.first;
    }
    printf("480 phones: at most %.1f turns per minute, %u rows between lowest and highest in the second half, hottest %.1f C, %.1f C after 30 s\n",worst,span,early,hottest);
    assert(worst<=4 && span<=3 && early<105 && hottest<96);
    puts("PASS warm phones");
}
int main(void) {srand(1);tables();names();line();steps();readings();model();return 0;}
