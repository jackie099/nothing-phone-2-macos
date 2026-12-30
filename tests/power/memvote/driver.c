/* PongMemVote.c itself on a made-up voting block: what it loads, stores and sends, every way to fail, and what is left. */
#include <assert.h>
#define vote gpu_vote
#include "PongAdrenoPower.c"
#undef vote
#include "PongMemVote.c"
#include "db.h"

int root=1,wakeups; char out[8192]; uint64_t clock_now=1000000,pong_gpu_touch_at; uint32_t pong_edge_frames; unsigned slept; bool no_thread;
static bool dark,lease,busy_lease; static unsigned gpu=5,touch=208; static uint32_t governor[3];
bool pong_panel_dark(void) {return dark;}
unsigned pong_gpu_state(void) {return gpu;}
unsigned pong_touch_state(void) {return touch;}
uint32_t pong_cpufreq_khz(unsigned d) {return governor[d];}
static unsigned cool=6;                              // PongHeat.c has its own test in ../cpu
unsigned pong_heat_cap(unsigned g,const uint32_t *clock,unsigned top) {assert(g==PongHeatMem && top==6 && !clock[0] && clock[4]==2092 && clock[6]==3196);return cool;}
static bool alone;                                  // The last core: it may take the lease, not wait for it
bool pong_adsp_try_tcs(void) {assert(!lease);return busy_lease?false:(lease=true);}
bool pong_adsp_take_tcs(void) {assert(!alone);return pong_adsp_try_tcs();}
void pong_adsp_drop_tcs(void) {assert(lease);lease=false;}
void IODelay(unsigned us) {clock_now+=us*19;}
void IOSleep(unsigned ms) {assert(!alone);clock_now+=ms*19200ull;}
static double load[CpuCount]; static uint64_t idles[CpuCount];
uint64_t pong_cpu_idle_mach(int c) {return idles[c];}
static PongPowerTables tables; static bool tables_up=true;
const PongPowerTables *pong_gpu_power_table(void) {return tables_up?&tables:NULL;}

/* The voting block. The lists are written out here on purpose, not taken from the header. */
static const uint32_t readable[]={0x0,0xc,0xd00,0xd04},writable[]={0xd00,0xd08},slots[]={0xd00,0xfa0,0x1240};
static uint32_t reg[0x4000/4],before[0x4000/4];
static uint32_t vote[3],staged[3],domain[3]; static bool has[3];
static unsigned loads,stores,sent,refuse_load,refuse_store,flight; static int slow; static uint32_t addresses[3]={0x5000c,0x50010,0x50014};
// Silent: no request is ever answered. Zero, Junk: only what a read brings. Deaf: the trigger is not taken, every word stays
static enum { Answers,Silent,Zero,Junk,Deaf } mood;
// latch: IRQ_STATUS works. raw: it collects also with the bit in IRQ_ENABLE off, and shows it once that is on. sticky: "done" of
// the request before stands until the slot is seen busy, else until it is armed
static bool latch,sticky,raw,stuck;                  // stuck: a bit in IRQ_STATUS can not be acknowledged
static unsigned pause_at,ops,deaf_for,fast;         // The thread loses the CPU before this load or store; so many triggers are not
                                                    // taken; loads until a request is through
enum { Ro=1,Rw=2 };
vm_offset_t ml_io_map(vm_offset_t p,vm_size_t n) {assert(p==0x17a20000 && n==0x4000);return p|(uintptr_t)Rw<<32;}
vm_offset_t ml_io_map_with_prot(vm_offset_t p,vm_size_t n,vm_prot_t prot) {
    assert(prot==VM_PROT_READ && ((p==0x17a20000 && n==0x4000) || (p==0x80860000 && n==0x20000)));
    return p|(uintptr_t)Ro<<32;
}
static bool allowed(uint32_t at,bool write) {
    for(unsigned i=0;i<(write?2:4);i++)if(at==(write?writable:readable)[i])return true;
    for(unsigned s=0;s<3;s++) {
        const uint32_t o=at-slots[s];
        if(o==0x10 || o==0x14 || o==0x1c || (!write && o==0x18))return true;
        for(unsigned n=0;n<(write?3:16);n++) {const uint32_t c=o-0x30-20*n;if(c==0 || c==4 || c==8 || (!write && (c==0xc || c==0x10)))return true;}
    }
    return false;
}
static unsigned which(uint32_t address) {for(unsigned i=0;i<3;i++)if(addresses[i]==address)return i;assert(!"foreign address");return 0;}
static void finish(void) {
    const unsigned s=flight-1; uint32_t *t=&reg[slots[s]/4];
    for(unsigned n=0;n<3;n++)if(t[7]>>n&1) {
        uint32_t *c=&t[0x30/4+5*n];
        const unsigned i=which(c[1]);
        c[3]=c[0]&0x100?0x10101:0x101;
        if(c[0]&0x10000) {
            staged[i]=c[2]&0x3fffffff;has[i]=true;
            if(c[2]>>30&1)for(unsigned k=0;k<3;k++)if(has[k] && domain[k]==domain[i]) {vote[k]=staged[k];has[k]=false;}
        } else c[4]=mood==Zero?0:mood==Junk?0x9abcdef0:vote[i];
    }
    t[6]=1;flight=0;sent++;
    if(latch && (raw || (reg[0xd00/4]>>s&1)))reg[0xd04/4]|=1u<<s;    // Masked, it tells nothing: the phone, 2026-12-22
}
static void step_op(void) {
    if(++ops!=pause_at)return;
    clock_now+=300*19200ull;                       // 0.3 s without the CPU: whatever was on its way has arrived
    if(flight && mood!=Silent)finish();
}
int pong_gpu_ld32(uintptr_t a,uint32_t *v) {
    const uint32_t p=(uint32_t)a;
    assert(!(p&3) && (a>>32==Ro || a>>32==Rw));
    if(p>=0x80860000 && p<0x80880000) {memcpy(v,db+(p-0x80860000),4);return 0;}
    assert(p>=0x17a20000 && p<0x17a24000 && allowed(p-0x17a20000,false));
    loads++;step_op();
    if(refuse_load && !--refuse_load)return 1;
    if(flight && --slow==3 && fast>3) {                 // Until then the block still shows the request before this one
        uint32_t *t=&reg[slots[flight-1]/4];
        t[6]=0;
        for(unsigned n=0;n<3;n++)if(t[7]>>n&1)t[0x30/4+5*n+3]=0;
    }
    if(flight && mood!=Silent && slow<=0)finish();
    *v=reg[(p-0x17a20000)/4];
    if(raw && p==0x17a20d04)*v&=reg[0xd00/4];
    return 0;
}
int pong_gpu_st32(uintptr_t a,uint32_t v) {
    const uint32_t at=(uint32_t)a-0x17a20000;
    assert(a>>32==Rw && at<0x4000 && allowed(at,true) && lease && ((gpu==5 && touch==208) || alone));
    stores++;step_op();
    assert(!flight);                                    // Never while a request is on its way
    if(refuse_store && !--refuse_store)return 1;
    if(at==0xd08) {if(!stuck)reg[0xd04/4]&=~v;return 0;}
    reg[at/4]=v;
    for(unsigned s=0;s<3 && !sticky;s++)if(at==slots[s]+0x14 && v==0x10000)for(unsigned n=0;n<3;n++)reg[(at-0x14+0x3c+20*n)/4]=0;
    for(unsigned s=0;s<3;s++)if(at==slots[s]+0x14 && v==0x1010000) {
        uint32_t *t=&reg[slots[s]/4];
        unsigned acks=0;
        assert(t[7] && t[7]<8 && (reg[0xd00/4]>>s&1) && !(reg[0xd04/4]>>s&1));
        for(unsigned n=0;n<3;n++)if(t[7]>>n&1) {
            const uint32_t *c=&t[0x30/4+5*n];
            which(c[1]);
            assert(c[0]==0x108 || c[0]==(c[2]>>30&1?0x10108u:0x10008u));
            assert(c[0]==0x108 || !(c[2]>>31 || (c[2]>>28&1)));
            if(c[0]!=0x108 && which(c[1])==1)assert((c[2]&0x3fff)<=pong_mem_units(&mv.bcm[1],13085937,4) || (c[2]&0x3fff)==(vote[1]&0x3fff));
            if(c[0]&0x100)acks|=1u<<n;
        }
        assert(t[4]==acks);
        if(mood==Deaf || (deaf_for && deaf_for--))return 0;
        flight=s+1;slow=(int)fast;
    }
    return 0;
}
static int call(int (*f) SYSCTL_HANDLER_ARGS,int arg,const int *set) {struct sysctl_oid o; struct sysctl_req r={out,set};return f(&o,NULL,arg,&r);}
static int set(int mode) {return call(sysctl_pong_memvote,0,&mode);}
static int knob(int i,int v) {return call(sysctl_pong_memvote_knob,i,&v);}
static int ask(void) {const int one=1;return call(sysctl_pong_memvote_read,0,&one);}
static const char *stats(void) {assert(!call(sysctl_pong_memvote_stats,0,NULL));return out;}
static void pass(unsigned ms) {
    const uint64_t t=ms*19200ull;
    clock_now+=t;
    for(int c=0;c<CpuCount;c++)idles[c]+=(uint64_t)(t*(1-load[c]));
    lck_mtx_lock(&memvote_lock);slept=mv.mode==1?memvote_step():0;lck_mtx_unlock(&memvote_lock);
}
static void passes(unsigned ms) {for(unsigned at=0;at<ms && mv.mode==1;at+=slept?slept:8)pass(slept?slept:8);}
static const struct bcm_facts facts[]={{600000,16,0},{762939,4,1},{0,0,1}};
static uint32_t peak(unsigned level,unsigned i) {return pong_mem_units(&mv.bcm[i],i?pong_mem_level[level].dram:pong_mem_level[level].cache,i?4:16);}
static const uint32_t *firmware;                    // Its votes, for a test in which the driver finds them
/* A fresh boot. left: the firmware's votes. */
static void boot(const uint32_t left[3]) {
    firmware=NULL;
    PongPowerInputs in=make_db(facts);
    assert(!PongAdrenoBuildPowerTables(&in,PongAdrenoBootPowerLevel,&tables));
    memset(&mv,0,sizeof mv);floor_low=PONG_MEM_DISK_VOTES;disk_busy=disk_waits=disk_late=0;mv.error="none";rule=pong_mem_default;fixed_level=1;
    memset(reg,0,sizeof reg);memset(load,0,sizeof load);memset(governor,0,sizeof governor);memset(has,0,sizeof has);
    reg[0]=0x20700;reg[3]=16u<<27|8<<12;reg[0xd00/4]=1;
    for(unsigned s=0;s<3;s++) {
        uint32_t *t=&reg[slots[s]/4];
        t[6]=1;t[4]=s;
        for(unsigned n=0;n<16;n++) {t[12+5*n]=0x10108;t[13+5*n]=0x30000+16*n;t[14+5*n]=n;t[15+5*n]=0x10101;}
    }
    reg[(slots[1]+0x34+20*4)/4]=0x50010;reg[(slots[1]+0x38+20*4)/4]=0x60000123;
    memcpy(before,reg,sizeof reg);
    for(unsigned i=0;i<3;i++) {vote[i]=left?left[i]:0;domain[i]=facts[i].domain;}
    loads=stores=sent=refuse_load=refuse_store=flight=ops=pause_at=deaf_for=0;mood=Answers;latch=sticky=true;raw=stuck=false;fast=12;lease=busy_lease=dark=false;gpu=5;touch=208;tables_up=true;slept=0;pong_gpu_touch_at=0;
}
/* Every word of the block that software can see is as the firmware left it, but for "done" of the used commands. */
static void same(void) {
    for(unsigned i=0;i<0x4000/4;i++) {
        bool status=false;
        for(unsigned s=0;s<3;s++)for(unsigned n=0;n<3;n++)status|=i==(slots[s]+0x3c+20*n)/4 || i==(slots[s]+0x40+20*n)/4;
        assert(status || reg[i]==before[i]);
    }
    assert(!lease && !flight);
}
/* What an idle phone gets: with the low floor and by load the idle GPU's row, else the firmware's vote, or level 4. */
static uint32_t lowest(unsigned i) {
    return floor_low && mv.mode==1?PONG_MEM_VALID|pong_mem_units(&mv.bcm[i],1761718,i?4:16):firmware?firmware[i]:PONG_MEM_VALID|peak(4,i);
}
static void is_level(unsigned l) {
    for(unsigned i=0;i<2;i++) {
        const uint32_t low=lowest(i);
        assert(vote[i]==(peak(l,i)>(low&0x3fff)?(low&~0x3fffu)|peak(l,i):low));
    }
    assert(vote[2]==(PONG_MEM_VALID|8));
}
static void is_floor(void) {is_level(0);}

static void levels(void) {
    boot(NULL);
    root=0;assert(set(1)==EPERM && ask()==EPERM && knob(0,1)==EPERM && call(sysctl_pong_memvote_stats,0,NULL)==EPERM);root=1;
    assert(set(3)==EINVAL && set(-1)==EINVAL && knob(0,7)==EINVAL && knob(3,-1)==EINVAL && !set(0) && !loads && !stores);
    assert(strstr(stats(),"look=\"ok\"") && strstr(out,"MC0 address=50010 unit=762939 width=4 domain=1 sent=00000000") && strstr(out,"left: 1.4=60000123"));
    puts(out);
    assert(!stores && !sent && !mv.write);              // the read-only step
    assert(pong_memvote_set(PongMemUfs,0,2000000)==ENXIO && !stores && pong_memvote_set(PongMemUfs,0,0)==ENXIO && pong_memvote_set(4,1,1)==EINVAL);
    assert(!set(2) && !sent);same();  // levels below the lowest vote change nothing and send nothing
    for(int l=2;l<=6;l++) {assert(!knob(0,l));if(sent)is_level((unsigned)l);same();}
    const unsigned all=2;
    assert(sent==all && !knob(0,6) && sent==all && mv.latched==all && !mv.seen && !mv.again);
    // Other clients on top: averages add, peaks do not
    assert(!knob(0,2) && !pong_memvote_set(PongMemIris,500000,3000000) && !pong_memvote_set(PongMemUfs,12000000,12000000));
    assert(pong_mem_peak(vote[1])==pong_mem_units(&mv.bcm[1],12000000,4) && pong_mem_average(vote[1])==pong_mem_units(&mv.bcm[1],12500000,16));
    puts(stats());
    assert(!pong_memvote_set(PongMemIris,0,0) && !pong_memvote_set(PongMemUfs,0,0));is_level(2);
    assert(!set(0));is_floor();same();
    const unsigned n=sent;assert(!set(0) && sent==n && ask()==EBUSY);
    puts("PASS levels, clients, off");
}
static void by_load(void) {
    boot(NULL);
    assert(!set(1) && sent==PONG_MEM_DISK_VOTES && wakeups);
    if(PONG_MEM_DISK_VOTES)assert(mv.disk && pong_mem_peak(vote[1])==pong_mem_units(&mv.bcm[1],12000000,4));    // as if the disk had just asked
    passes(500);assert(sent==2*PONG_MEM_DISK_VOTES && slept==QuietMs);if(sent)is_floor();sent=0;    // an idle desktop sends nothing
    load[7]=1;pass(20);is_level(6);assert(sent==1);
    passes(1000);assert(sent==1 && slept==WindowMs);
    load[7]=0;passes(150);is_level(6);passes(100);is_floor();assert(sent==2);
    load[2]=1;pass(20);is_level(3);load[2]=0;passes(300);is_floor();
    wakeups=0;pong_gpu_touch_at=clock_now;pong_memvote_touch();assert(wakeups==1);
    pass(0);is_level(5);pong_memvote_touch();assert(wakeups==1);        // known: no more wakeups
    // Hot, with the finger down: level 4, and the finger does not wake a thread that can not do more. Then cool again
    cool=4;pass(8);is_level(4);pong_memvote_touch();assert(wakeups==1 && strstr(stats(),"hot=2"));
    cool=6;pass(8);is_level(5);
    passes(900);is_level(5);passes(500);is_floor();pong_gpu_touch_at=0;
    for(int i=0;i<20;i++) {pong_edge_frames++;pass(8);}
    is_level(4);passes(800);is_floor();
    governor[2]=1171200;load[7]=0.79;pass(20);is_level(3);governor[2]=0;
    dark=true;load[4]=load[5]=1;pass(8);is_floor();     // at once
    unsigned n=sent;wakeups=0;pong_gpu_touch_at=clock_now;pong_memvote_touch();passes(3000);assert(sent==n && !wakeups && slept==DarkMs);
    dark=false;pass(100);is_level(6);
    assert(!set(0));is_floor();same();
    n=sent;pass(100);assert(sent==n && !slept);wakeups=0;pong_memvote_touch();assert(!wakeups);
    puts("PASS policy on the driver");
}
static void base(void) {
    // The firmware voted nothing, less, more, or an average: off gives exactly that back
    static const uint32_t left[][3]={{0,0,0},{0x20000001,0x20000001,0},{0x20000fff,0x20000aaa,0x20000008},{0x20000000|5<<14|7,0x20000000|900<<14|2000,0x20000001}};
    for(unsigned k=0;k<4;k++) {
        boot(left[k]);
        assert(!ask() && mv.asked && !memcmp(vote,left[k],sizeof vote) && sent==8 && ask()==EBUSY);same();
        assert(!set(2) && !knob(0,6));
        for(unsigned i=0;i<2;i++)assert(pong_mem_peak(vote[i])>=pong_mem_peak(left[k][i]) && pong_mem_peak(vote[i])>=peak(6,i));
        assert(!set(0) && !memcmp(vote,left[k],sizeof vote));same();
        assert(!set(1));load[7]=1;pass(20);assert(memcmp(vote,left[k],sizeof vote));load[7]=0;passes(300);
        if(PONG_MEM_DISK_VOTES)is_floor();else assert(!memcmp(vote,left[k],sizeof vote));
        assert(!set(0) && !memcmp(vote,left[k],sizeof vote));
    }
    // The firmware's request still stands in a slot: off gives it back, nothing goes below it, nonsense is not believed
    static const uint32_t words[][3]={{0x6153dd92,0x61bde6d0,0x60000008},{0x6153dd92,0x61bde6d0,0},{0x6153dd92,0x60000001,0x60000008},{0xe153dd92,0x61bde6d0,0x60000008}};
    for(unsigned k=0;k<4;k++) {
        const uint32_t was[3]={words[k][0]&~PONG_MEM_COMMIT,words[k][1]&~PONG_MEM_COMMIT,words[k][2]&~PONG_MEM_COMMIT};
        boot(was);
        static const unsigned at[3]={2,0,6};
        for(unsigned i=0;i<3;i++) {reg[(slots[0]+0x34+20*at[i])/4]=addresses[i];reg[(slots[0]+0x38+20*at[i])/4]=words[k][i];}
        memcpy(before,reg,sizeof reg);
        if(!k)firmware=was;
        assert(strstr(stats(),!k?"base=firmware":"base=level 4") && !stores);
        assert(!set(2) && !knob(0,6));is_level(6);same();
        assert(!set(0));
        if(k)is_floor();else assert(!memcmp(vote,was,sizeof vote));
        for(int i=0;i<2;i++) {
            if(!i) {assert(!set(1));passes(50);}
            is_floor();
            if(!i) {load[7]=1;pass(20);is_level(6);load[7]=0;passes(300);}
        }
        assert(!set(0) && strstr(stats(),"owed=0"));
        if(k)is_floor();else assert(!memcmp(vote,was,sizeof vote));
        same();
    }
    // Hardware that does not tell: said so, off is the idle GPU's row, usable after root has cleared it
    for(int m=Zero;m<=Junk;m++) {
        boot(left[2]);mood=(typeof(mood))m;
        assert(ask()==EIO && !mv.asked);same();
        assert(strstr(stats(),m==Zero?"votes do not read back":"a vote does not read as one"));
        if(m==Junk)assert(!memcmp(vote,left[2],sizeof vote));   // nothing was voted
        const unsigned n=stores;assert(set(1)==EIO && set(2)==EIO && stores==n && !set(0) && !set(2) && !knob(0,6));is_level(6);assert(!set(0));is_floor();
    }
    puts("PASS the firmware's votes");
}
/* One thing goes wrong at every single load and store. The service stops, asks nothing more, and off still works unless a
 * slot was lost; whatever happens, no foreign address or register (assert in the model) and no vote above the top. */
static unsigned scenario(void) {
    int rc=set(2);
    if(!rc)rc=knob(0,6);
    if(!rc)rc=knob(0,5);
    if(!rc)rc=set(0);
    if(!rc)return 0;
    const unsigned n=stores;
    assert(!mv.mode && mv.errors==1 && strcmp(mv.error,"none"));
    for(int i=0;i<5;i++) {pass(8);pong_memvote_touch();assert(pong_memvote_set(PongMemUfs,0,5000000)!=0);}
    pong_memvote_set(PongMemUfs,0,0);
    assert(set(1)==EIO && set(2)==EIO && stores==n);
    return 1;
}
static void faults(void) {
    unsigned lost=0,back=0,total;
    boot(NULL);assert(!strcmp(stats()+7," error=\"none\"")||1);loads=stores=0;assert(!scenario());
    const unsigned all_loads=loads,all_stores=stores;
    for(unsigned kind=0;kind<2;kind++)for(unsigned k=1;k<=(kind?all_stores:all_loads);k++) {
        boot(NULL);stats();loads=stores=0;
        *(kind?&refuse_store:&refuse_load)=k;
        if(!scenario()) {fprintf(stderr,"fault %u/%u went unnoticed\n",kind,k);abort();}
        assert(!refuse_load && !refuse_store && !lease);
        if(mv.lost) {                                   // 0 gets the slot back as soon as the request is over, and not before
            lost++;
            for(unsigned i=0;set(0);i++)assert(i<5 && mv.lost && strstr(stats(),"0 tries"));
        } else {
            back++;same();
            assert(!set(0));
        }
        assert(strstr(stats(),"error=\"none\"") && strstr(out,"lost=0") && strstr(out,"owed=0"));same();
        if(mv.sent)is_floor();
        assert(!set(2) && !knob(0,6));is_level(6);assert(!set(0));is_floor();same();
    }
    total=lost+back;
    printf("PASS %u faults: %u gave the slot back at once, %u with the next 0\n",total,back,lost);
    // No answer at all, from the first, second or third request on; also when asking for the firmware's votes
    for(unsigned k=0;k<4;k++) {
        boot(NULL);
        if(k==3) {mood=Silent;assert(ask()==EIO);}
        else {assert(!set(2) && (!k || !knob(0,6)) && (k<2 || !knob(0,3)));mood=Silent;assert(knob(0,k==1?5:6)==EIO);}
        const unsigned n=stores;
        assert(mv.lost && flight && !lease && set(0)==EIO && set(1)==EIO && ask() && stores==n && strstr(stats(),"no answer") && strstr(out,k==3?"owed=0":"owed=1"));
        // Very late, but then: the slot is given back and the vote is sent again
        mood=Answers;for(unsigned i=0;set(0);i++)assert(i<5 && stores==n);
        same();assert(strstr(stats(),"owed=0"));
        if(k==3)assert(!ask() && mv.asked);else is_floor();
        assert(!set(2) && !knob(0,6));is_level(6);assert(!set(0));same();
    }
    // Slots busy, lease held, GPU not up: refused before anything is written, and usable again after 0
    for(unsigned k=0;k<7;k++) {
        boot(NULL);
        if(k==0)busy_lease=true;
        if(k==1)gpu=4;
        if(k==2)touch=100;
        if(k==3)reg[(slots[2]+0x18)/4]=0;
        if(k==4)reg[(slots[0]+0x14)/4]=1u<<24;
        if(k==5)for(unsigned s=0;s<3;s++)reg[(slots[s]+0x1c)/4]=1;
        if(k==6)reg[0xd04/4]=7;
        if(k==1 || k==2)assert(set(2)==EBUSY && set(1)==EBUSY && !stores && !mv.mode && !strcmp(mv.error,"none"));      // at boot: may be tried again
        else assert(!set(2) && knob(0,6)==EIO && !stores && set(2)==EIO && !mv.lost);
        busy_lease=false;gpu=5;touch=208;memcpy(reg,before,sizeof reg);
        assert(!set(0) && !stores && !set(2) && !knob(0,6));is_level(6);assert(!set(0));
    }
    // Something else than what this code knows: never starts
    for(unsigned k=0;k<7;k++) {
        boot(NULL);
        if(k==0)reg[0]=0x30000;
        if(k==1)reg[3]=2u<<27|8<<12;
        if(k==2)db[4]=0;
        if(k==3)tables.bandwidth[31+8*7+1]++;
        if(k==4)tables.bandwidth[24]+=4;
        if(k==5)tables_up=false;
        if(k==6)db[400+4*32+4]=0;                       // MC0 without a width
        assert(set(1)==EIO && set(2)==EIO && ask()==EIO && !stores && !set(0));
    }
    puts("PASS no answer, busy, unknown hardware");
}
/* The end of a request, on every kind of block: IRQ_STATUS works or not, old "done" words stand or go at the trigger, and the
 * request takes long, or is over before the first look. With one long pause of the thread at each load and store. */
static int round_trip(void) {int rc=set(2);if(!rc)rc=knob(0,6);if(!rc)rc=knob(0,5);return rc;}
static void ends(void) {
    unsigned pauses=0,twice=0;
    for(unsigned kind=0;kind<24;kind++)for(unsigned k=0,last=1;k<=last;k++) {
        const bool l=kind&1,st=kind&2;
        boot(NULL);stats();ops=0;pause_at=k;
        latch=l;sticky=st;raw=kind>=12;fast=(const unsigned[]){1,4,12}[kind/4%3];
        if(raw)reg[0xd04/4]=before[0xd04/4]=6;          // left by somebody who had the bit off
        const int rc=round_trip();
        if(raw)before[0xd04/4]=reg[0xd04/4]&=~4u;       // ours is acknowledged now, the other one not
        if(!k)last=ops;
        if(l || !st || fast>3) {                        // There is a proof
            assert(!rc);is_level(5);same();
            if(l || !st)assert(!mv.again && sent==2);
            else {assert(mv.again<=1);twice+=mv.again;}
        } else {                                        // None at all: said so, and the slot is free
            assert(rc==EIO && !mv.lost && strstr(stats(),"trigger not taken") && strstr(out,"owed=1") && sent==2);same();
            fast=12;assert(!set(0));is_floor();same();
        }
        pauses+=k!=0;
    }
    printf("PASS end of a request: %u pauses, %u requests sent again\n",pauses,twice);
    // The trigger is not taken: never believed, nothing in force changed. The slot is free again if its words say "done", the old
    // ones; if they do not, it can not be told from a request on its way, and is kept
    for(unsigned kind=0;kind<4;kind++) {
        boot(NULL);latch=kind&1;sticky=kind&2;
        if(!sticky) {
            assert(!round_trip());is_level(5);
            mood=Deaf;assert(knob(0,6)==EIO && mv.lost && strstr(stats(),"no answer"));is_level(5);
            const unsigned n=stores;for(int i=0;i<3;i++)assert(set(0)==EIO && stores==n);
            continue;
        }
        assert(!round_trip());is_level(5);
        mood=Deaf;assert(knob(0,6)==EIO && !mv.lost && mv.again==1 && !mv.mode && strstr(stats(),"trigger not taken"));is_level(5);same();
        const unsigned n=stores;assert(set(1)==EIO && stores==n && set(0)==EIO && stores!=n);is_level(5);same();
        mood=Answers;assert(!set(0));is_floor();same();
        assert(!round_trip());deaf_for=1;assert(!knob(0,6) && mv.again==3);is_level(6);same();assert(!set(0));is_floor();
    }
    // A bit in IRQ_STATUS from before that does not go away would prove anything: nothing is sent
    boot(NULL);raw=stuck=true;reg[0xd04/4]=before[0xd04/4]=4;
    assert(knob(0,6)==0 && set(2)==EIO && !sent && !mv.lost && !mv.unsure && strstr(stats(),"not staged"));same();
    puts("PASS trigger not taken");
}
static uint32_t disk_words(void) {return pong_mem_units(&mv.bcm[1],12000000,4);}
/* The thread of the disk waits: what the worker does meanwhile (threads.c has it with real threads). */
static unsigned blocks,worker_after; static bool worker_deaf;
void blocked(void) {
    assert(!memvote_lock);                              // the disk holds none of our locks while it sleeps
    clock_now+=1920;                                    // 0.1 ms
    if(++blocks>=worker_after) {if(worker_deaf)mood=Deaf;pass(0);}
    else clock_now+=10*19200ull;
}
static void disk(void) {
    boot(NULL);floor_low=0;worker_after=1;
    assert(pong_memvote_disk() && !stores);pong_memvote_ufs_done();     // off: go on
    pass(1000);assert(!set(1));passes(100);assert(!sent);
    // The high floor: never waits
    wakeups=0;assert(!pong_memvote_disk() && wakeups==1 && !blocks);pong_memvote_ufs_done();pass(1);
    assert(pong_mem_peak(vote[1])==disk_words() && sent==1 && pong_memvote_disk() && wakeups==2);pong_memvote_ufs_done();
    for(int i=0;i<40;i++) {passes(100);assert(pong_memvote_disk());pong_memvote_ufs_done();}
    assert(sent==1);
    load[7]=1;pass(20);is_level(6);load[7]=0;passes(300);dark=true;pass(100);
    assert(pong_mem_peak(vote[1])==disk_words());
    dark=false;passes(700);is_level(0);assert(!mv.disk && !blocks);
    // One command that the chip takes three seconds for: the memory stays fast
    pong_memvote_disk();pass(1);passes(3000);assert(mv.disk && pong_mem_peak(vote[1])==disk_words());pong_memvote_ufs_done();
    passes(400);assert(mv.disk);passes(200);assert(!mv.disk);
    // Down with the floor: not before the disk's vote has run out once
    const int low=1,high=0;
    assert(!call(sysctl_pong_memvote_floor,0,&low) && floor_low && mv.disk && pong_mem_peak(vote[1])==disk_words());
    pass(1);assert(!mv.disk && pong_mem_peak(vote[1])==pong_mem_units(&mv.bcm[1],1761718,4));
    // Now a request waits until its vote is in force
    unsigned n=sent;assert(pong_memvote_disk() && blocks==1 && sent==n+1 && mv.disk && pong_mem_peak(vote[1])==disk_words() && disk_waits==1 && !disk_late);
    passes(5000);assert(mv.disk);assert(pong_memvote_disk() && blocks==1);pong_memvote_ufs_done();passes(5000);assert(mv.disk);   // nested
    pong_memvote_ufs_done();passes(600);assert(!mv.disk && pong_mem_peak(vote[1])==pong_mem_units(&mv.bcm[1],1761718,4));
    // The worker comes late, then not at all
    blocks=0;worker_after=20;assert(pong_memvote_disk() && blocks==20 && !disk_late);pong_memvote_ufs_done();passes(600);
    blocks=0;worker_after=1000;assert(!pong_memvote_disk() && blocks==DiskWaitMs/10 && disk_late==1);pong_memvote_ufs_done();worker_after=1;pass(1);passes(600);
    // Up again; a fixed level and off have the high floor
    assert(!call(sysctl_pong_memvote_floor,0,&high) && mv.disk && pong_mem_peak(vote[1])==disk_words());pass(1);
    assert(pong_mem_peak(vote[1])==peak(4,1) && !call(sysctl_pong_memvote_floor,0,&low));pass(1);assert(pong_mem_peak(vote[1])<peak(1,1));
    assert(!set(2) && !knob(0,1) && pong_mem_peak(vote[1])==peak(4,1) && !mv.on && pong_memvote_disk());pong_memvote_ufs_done();
    assert(!set(1) && mv.disk && pong_mem_peak(vote[1])==disk_words());passes(600);assert(!mv.disk && pong_mem_peak(vote[1])<peak(1,1));
    assert(!set(0) && pong_mem_peak(vote[1])==peak(4,1) && pong_memvote_disk());pong_memvote_ufs_done();
    // The voting block does not take the disk's vote: the service goes off, the disk goes on, and the way back up is tried
    assert(!set(1));passes(600);blocks=0;worker_deaf=true;assert(pong_memvote_disk() && blocks==1 && !mv.mode && !mv.on);pong_memvote_ufs_done();worker_deaf=false;
    mood=Answers;pass(1000);assert(!set(0) && !set(1));passes(600);
    blocks=0;deaf_for=2;assert(pong_memvote_disk() && !mv.mode && !mv.lost && pong_mem_peak(vote[1])==peak(4,1));pong_memvote_ufs_done();
    assert(strstr(stats(),"floor=1 disk: under way=0"));
    const int bad=2;root=0;assert(call(sysctl_pong_memvote_floor,0,&low)==EPERM);root=1;assert(call(sysctl_pong_memvote_floor,0,&bad)==EINVAL);
    puts("PASS the disk");
}
/* The question what is voted (PongSleepVotes.c), by a thread and by the last core before a deep sleep. */
static void held(void) {
    const uint32_t left[3]={0x20000005,0x20000123,0x20000008},ask3[7]={0x5000c,0x50010,0x50014,0x50010,0x50014,0x5000c,0x50014}; uint32_t now[7];
    boot(left);alone=true;
    assert(pong_memvote_held(ask3,now,7,true)==EBUSY && !stores);    // the block is not mapped here: the first question is a thread's
    alone=false;assert(!pong_memvote_held(ask3,now,7,false) && sent==3);same();
    memset(now,0,sizeof now);alone=true;touch=0;gpu=0;               // those drivers may be asleep already
    assert(!pong_memvote_held(ask3,now,7,true) && !lease && !mv.alone && sent==6);same();
    for(unsigned i=0;i<7;i++)assert(now[i]==left[which(ask3[i])]);
    assert(vote[0]==left[0] && vote[1]==left[1] && vote[2]==left[2]);
    busy_lease=true;stores=0;assert(pong_memvote_held(ask3,now,7,true)==EBUSY && !stores);busy_lease=false;
    mood=Silent;assert(pong_memvote_held(ask3,now,7,true)==EIO && mv.lost && !lease);
    stores=0;assert(pong_memvote_held(ask3,now,7,true)==EBUSY && !stores);
    alone=false;gpu=5;touch=208;
    puts("PASS what is voted");
}
int main(void) {levels();by_load();base();faults();ends();disk();held();return 0;}
