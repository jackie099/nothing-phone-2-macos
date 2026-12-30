/* PongSleepVotes.c on a made-up voting block: what is given up, what comes back, in which order it is written, and every refusal. */
#include <assert.h>
#include "PongSleepVotes.c"
int root=1,wakeups; char out[8192]; uint64_t clock_now; unsigned slept; bool no_thread; void blocked(void) {}

static uint32_t block_words[0x4000/4],db[0x20000/4]; static unsigned stores,refuse,wrong; static uint32_t version=0x20700;
static uint32_t votes[PongVoteNames]; static int unreadable; static bool was_alone;
enum {MapDb=0x10000000,MapBlock=0x20000000};
vm_offset_t ml_io_map(vm_offset_t p,vm_size_t n) {assert(p==0x17a20000 && n==0x4000);return MapBlock;}
vm_offset_t ml_io_map_with_prot(vm_offset_t p,vm_size_t n,vm_prot_t r) {assert(p==0x80860000 && n==0x20000 && r==VM_PROT_READ);return MapDb;}
int pong_gpu_ld32(uintptr_t a,uint32_t *v) {
    if(a>=MapBlock) {
        const uint32_t at=(uint32_t)a-MapBlock;
        if(!at) {*v=version;return 0;}
        assert(at>=0xd00 && at<0xd00+7*0x2a0);
        *v=block_words[at/4]^(wrong && at==wrong);
    } else *v=db[(a-MapDb)/4];
    return 0;
}
static struct {uint32_t at,value;} log[400];
int pong_gpu_st32(uintptr_t a,uint32_t v) {
    const uint32_t at=(uint32_t)a-MapBlock,o=(at-0xd00)%0x2a0,set=(at-0xd00)/0x2a0;
    assert(set>=3 && set<=6);                           // never the slots that send at once, nor the fast one
    assert(o==0x10 || o==0x1c || (o>=0x30 && o<0x30+16*20 && (o-0x30)%20<=8));
    log[stores].at=at;log[stores].value=v;
    if(++stores==refuse)return 1;
    block_words[at/4]=v;
    return 0;
}
int pong_memvote_held(const uint32_t *a,uint32_t *v,unsigned n,bool alone) {
    assert(n==PongVoteNames);was_alone=alone;
    for(unsigned i=0;i<n;i++) {assert(a[i]>>16==3 || a[i]>>16==5);v[i]=votes[i];}
    return unreadable;
}
static void rows(void) {                                // two tables as in the phone, rails and buses; the last name is missing on request
    uint8_t *b=(uint8_t *)db;
    memset(db,0,sizeof db);db[1]=0x0c0330db;
    unsigned at=0;
    for(unsigned t=0;t<2;t++) {
        const unsigned kind=t?5:3; unsigned n=0;
        db[2+4*t]=kind|at<<16;
        for(unsigned i=0;i<PongVoteNames;i++) {
            if((strstr(pong_vote_names[i].name,".lvl")!=NULL)==(t==1))continue;
            strncpy((char *)b+144+at,pong_vote_names[i].name,8);
            const uint32_t address=kind<<16|0x10*n;memcpy(b+144+at+16,&address,4);
            at+=24;n++;
        }
        db[3+4*t]=n<<16;
    }
}
static int call(int (*f) SYSCTL_HANDLER_ARGS,const int *set) {struct sysctl_oid o; struct sysctl_req r={out,set};return f(&o,NULL,0,&r);}
static int give(int which) {return call(votes_parts,&which);}
static uint32_t word(unsigned set,unsigned n,unsigned reg) {return block_words[(0xd00+0x2a0*set+20*n+reg)/4];}
static unsigned number(const char *name) {for(unsigned i=0;i<PongVoteNames;i++)if(!strcmp(pong_vote_names[i].name,name))return i;abort();}
static void off(void) {for(unsigned s=3;s<7;s++)assert(!block_words[(0xd00+0x2a0*s+0x1c)/4]);}

int main(void) {
    assert(!pong_sleep_votes_write(7) && !stores);       // nothing asked for, nothing touched
    // Unknown hardware: never
    rows();version=0x30000;assert(give(1)==ENXIO);version=0x20700;
    db[1]=0;assert(give(1)==ENXIO);rows();
    ((uint8_t *)db)[144+24]='?';assert(give(1)==ENXIO && !parts);rows();
    root=0;assert(give(1)==EPERM);root=1;assert(give(8)==EINVAL && give(-1)==EINVAL && !give(1) && !stores);

    votes[number("MC0")]=0x21bde6d0;votes[number("SN0")]=0x20000001;votes[number("ACV")]=0x20000008;votes[number("MM0")]=0x2217d09f;
    votes[number("cx.lvl")]=5;votes[number("mx.lvl")]=7;votes[number("mmcx.lvl")]=3;votes[number("ebi.lvl")]=4;
    // Buses only. All other uses of the block stay: a request that is through may stand in its slot.
    block_words[(0xd00+0x1c)/4]=1;block_words[(0xd00+0x18)/4]=1;
    assert(pong_sleep_votes_write(7)==3 && was_alone);
    const uint32_t mask=7;
    for(unsigned n=0;n<3;n++) {
        const uint32_t held[3]={0x21bde6d0,0x20000001,0x20000008};
        assert(word(3,n,0x30)==0x10008 && word(3,n,0x38)==0x40000000 && word(5,n,0x30)==0x10108 && word(5,n,0x38)==(held[n]|0x40000000));
        assert(word(3,n,0x34)==word(5,n,0x34) && word(3,n,0x34)>>16==5);
    }
    assert(block_words[(0xd00+0x2a0*3+0x1c)/4]==mask && block_words[(0xd00+0x2a0*5+0x1c)/4]==mask && block_words[(0xd00+0x2a0*5+0x10)/4]==mask && !block_words[(0xd00+0x2a0*3+0x10)/4]);
    // No enable before the last word of its set, and first of all every old set is switched off
    for(unsigned i=0;i<4;i++)assert((log[i].at-0xd00)%0x2a0==0x1c && !log[i].value);
    for(unsigned i=4,on=0;i<stores;i++) {
        const uint32_t o=(log[i].at-0xd00)%0x2a0;
        if(o==0x1c)on=1; else assert(!on || o==0x10);
    }
    pong_sleep_votes_drop();off();
    assert(!call(votes_list,NULL) && !was_alone && strstr(out,"MC0      50000 21bde6d0 asleep 40000000 awake 61bde6d0") && strstr(out,"ebi.lvl") && !strstr(strstr(out,"ebi.lvl"),"asleep"));
    stores=0;pong_sleep_votes_drop();                   // twice does no harm

    // Everything: the buses go before the rails; a rail wakes with its own level, without the bits of a bus
    assert(!give(7));for(unsigned i=0;i<PongVoteNames;i++)if(strstr(pong_vote_names[i].name,".lvl")==NULL)votes[i]=0x20000001+i;else votes[i]=1+i%9;
    stores=0;assert(pong_sleep_votes_write(7)==23);
    bool rail=false;
    for(unsigned i=0;i<23;i++) {
        const unsigned s=i/16,n=i%16; const uint32_t a=word(3+s,n,0x34);
        if(a>>16==3) {if(i>18)rail=true;assert(word(3+s,n,0x38)==0 && word(5+s,n,0x38) && word(5+s,n,0x38)<16);} else assert(!rail);
    }
    assert(rail && block_words[(0xd00+0x2a0*3+0x1c)/4]==0xffff && block_words[(0xd00+0x2a0*4+0x1c)/4]==0x7f && block_words[(0xd00+0x2a0*6+0x10)/4]==0x7f);
    const unsigned all=stores;pong_sleep_votes_drop();off();

    // The rails and the display only with leave
    stores=0;assert(!pong_sleep_votes_write(0) && !stores);
    assert(pong_sleep_votes_write(1)==17);for(unsigned i=0;i<17;i++)assert(word(3+i/16,i%16,0x34)>>16==5);
    assert(pong_sleep_votes_write(3)==21 && pong_sleep_votes_write(5)==19);pong_sleep_votes_drop();off();

    // Refusals leave no set behind
    for(unsigned k=1;k<=all;k++) {
        stores=0;refuse=k;const int rc=pong_sleep_votes_write(7);refuse=0;
        assert(rc==-5 && !table.count);
        if((log[k-1].at-0xd00)%0x2a0!=0x1c)off();
    }
    stores=0;wrong=0xd00+0x2a0*5+0x38;assert(pong_sleep_votes_write(7)==-5);off();wrong=0;
    block_words[(0xd00+0x18)/4]=0;stores=0;assert(pong_sleep_votes_write(7)==-16);off();block_words[(0xd00+0x18)/4]=1;
    unreadable=1;assert(pong_sleep_votes_write(7)==-2);unreadable=0;
    votes[number("SN1")]=0x80000001;assert(pong_sleep_votes_write(7)==-3);votes[number("SN1")]=1;assert(pong_sleep_votes_write(7)==-3);votes[number("SN1")]=0;
    votes[number("cx.lvl")]=16;assert(pong_sleep_votes_write(7)==-3);votes[number("cx.lvl")]=0;
    for(unsigned i=0;i<PongVoteNames;i++)votes[i]=0;
    stores=0;assert(!pong_sleep_votes_write(7) && !stores);
    assert(!give(0) && !pong_sleep_votes_write(7) && !stores);
    puts("PASS sleep votes");
}
