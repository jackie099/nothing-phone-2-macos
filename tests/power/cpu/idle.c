/* PongClockIdle.c itself against a made-up control processor: the order of the stores, what each answer leads to, and that nothing else is touched. */
#include <assert.h>
#include "PongClockIdle.c"

int root=1; char out[8192];
void IODelay(unsigned us) {(void)us;}
enum { Good,Busy,Silent,Wrong,Refuses,Breaks };       // What the control processor does with a message
static int how,after; static uint32_t shared[ChannelSize/4],value[32]={[GetOn]=1,[GetDelay]=54}; static unsigned loads,stores,bells,refuse_load,refuse_store,late;
vm_offset_t ml_io_map(vm_offset_t p,vm_size_t n) {assert((p==0x17d08000 || p==0x17400000) && n==0x4000);return p;}
static uint32_t sent[4];                               // The payload of the last message that was rung for
static void answer(void) {
    const uint32_t header=shared[Header/4],message=header&0xff,protocol=header>>10&0xff;
    if(how==Silent)return;
    if(how==Breaks) {shared[Status/4]=Failed;return;}
    shared[Payload/4]=0;shared[Length/4]=8;
    if(how==Wrong)shared[Header/4]^=1<<18;
    if(how==Refuses)shared[Payload/4]=(uint32_t)-1;
    else if(protocol==Base) {shared[Payload/4+1]=0x20000;shared[Length/4]=12;}
    else if(message==SetOn || message==SetDelay)value[message+1]=sent[0];
    else if(message==GetOn || message==GetDelay) {shared[Payload/4+1]=value[message];shared[Length/4]=12;}
    else if(message==GetWork || message==GetSpeed) {for(int i=1;i<4;i++)shared[Payload/4+i]=(uint32_t)i;shared[Length/4]=20;}
    shared[Status/4]=Free;
}
int pong_gpu_ld32(uintptr_t a,uint32_t *v) {
    loads++;
    if(refuse_load && !--refuse_load)return 1;
    assert(!(a&3) && a>=0x17d09400 && a<0x17d09800);
    if(after && a==0x17d09400+Status && !--after)answer();
    *v=shared[(a-0x17d09400)/4];
    return 0;
}
int pong_gpu_st32(uintptr_t a,uint32_t v) {
    static uint32_t order;
    stores++;
    if(refuse_store && !--refuse_store)return 1;
    if(a==0x1740000c) {                                // The doorbell: everything is there, and polling is asked for
        assert(v==1u<<28 && order>=4 && !shared[Status/4] && !shared[Flags/4] && shared[Length/4]>=4 && shared[Length/4]<=12);
        const uint32_t header=shared[Header/4],message=header&0xff;
        assert(!(header>>8&3) && header>>28==0 && ((header>>10&0xff)==Clocks || (header>>10&0xff)==Base));
        memcpy(sent,&shared[Payload/4],sizeof sent);
        bells++;order=0;after=1+(int)late;
        if((header>>10&0xff)==Clocks && (message==SetOn || message==SetDelay))assert(shared[Length/4]==8);
        return 0;
    }
    assert(!(a&3) && a>=0x17d09400 && a<0x17d09400+Payload+8);
    if(a==0x17d09400+Status)assert(shared[Status/4]&Free && !v);
    else assert(!shared[Status/4]);                    // The channel was taken first
    shared[(a-0x17d09400)/4]=v;order++;
    return 0;
}
static void fresh(void) {memset(&rest,0,sizeof rest);memset(shared,0,sizeof shared);shared[Status/4]=Free;how=Good;after=0;late=0;refuse_load=refuse_store=0;}
static int call(int (*f) SYSCTL_HANDLER_ARGS,int arg,const int *set) {struct sysctl_oid o;struct sysctl_req r={out,set};return f(&o,NULL,arg,&r);}

int main(void) {
    fresh();clock_idle_start();
    assert(bells==1 && sent[0]==StartDelay && !rest.error);
    // Reading and writing
    int v=0;
    fresh();assert(!call(sysctl_pong_clock_idle,SetOn,&v) && sent[0]==0 && bells==3);
    v=1;assert(!call(sysctl_pong_clock_idle,SetOn,&v) && value[GetOn]==1);
    v=5000;assert(!call(sysctl_pong_clock_idle,SetDelay,&v) && sent[0]==5000 && value[GetDelay]==5000 && bells==7);
    const unsigned before=bells;
    v=2;assert(call(sysctl_pong_clock_idle,SetOn,&v)==EINVAL && bells==before+1);      // Read, but not written
    v=-1;assert(call(sysctl_pong_clock_idle,SetDelay,&v)==EINVAL);
    assert(!call(sysctl_pong_clock_idle_stats,0,NULL) && strstr(out,"speed: 1 2 3") && strstr(out,"error: none"));
    root=0;assert(call(sysctl_pong_clock_idle,SetOn,NULL)==EPERM && call(sysctl_pong_clock_idle_stats,0,NULL)==EPERM);root=1;
    // A slow answer is waited for; one that never comes ends it for good, and nothing is stored into a channel that is not ours
    fresh();late=300;assert(!call(sysctl_pong_clock_idle,SetOn,NULL));
    static const struct { int how; const char *why; } bad[]={{Silent,"no answer"},{Wrong,"the answer to something else"},{Breaks,"the channel failed"}};
    for(unsigned i=0;i<3;i++) {
        fresh();how=bad[i].how;assert(call(sysctl_pong_clock_idle,SetOn,NULL)==EIO && !strcmp(rest.error,bad[i].why));
        const unsigned s=stores,l=loads;how=Good;
        assert(call(sysctl_pong_clock_idle,SetOn,NULL)==EIO && s==stores && l==loads);
    }
    fresh();shared[Status/4]=0;const unsigned s=stores;assert(call(sysctl_pong_clock_idle,SetOn,NULL)==EIO && s==stores && rest.error);
    // Refused by the other side: an error, and the next message goes on
    fresh();how=Refuses;assert(call(sysctl_pong_clock_idle,SetOn,NULL)==EIO && !rest.error);how=Good;assert(!call(sysctl_pong_clock_idle,SetOn,NULL));
    // Every load and every store refused by the bus once
    unsigned n=0;
    for(unsigned k=1;;k++) {fresh();refuse_load=k;const int rc=call(sysctl_pong_clock_idle,SetOn,NULL);if(!rc)break;assert(rc==EIO && rest.error);n++;}
    for(unsigned k=1;;k++) {fresh();refuse_store=k;const int rc=call(sysctl_pong_clock_idle,SetOn,NULL);if(!rc)break;assert(rc==EIO && rest.error);n++;}
    printf("PASS %u messages, %u refused accesses, an answer that fails, is late, wrong or never comes\n",bells,n);
}
