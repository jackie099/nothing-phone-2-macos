/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Memory bandwidth votes for the CPU, storage and video (kern.pong_memvote). Off until root turns it on.
 *
 * The DRAM and cache clocks follow the highest vote of all processors in the phone. So far only the GPU's own controller
 * votes, so memory is slow whenever the GPU rests. This adds the vote of the apps processor, the one Linux casts there:
 * SH0, MC0 and ACV through one of the three active slots of the voting block, under the lease that audio, Wi-Fi, camera and
 * video share (pong_adsp_take_tcs). No other resource can be addressed: the three addresses come from cmd-db, and every
 * register goes through pong_mem_register(). Voltages are not named; the firmware picks them for the clock, as for the GPU.
 *
 * Nothing is sent before the first start. Off gives back what was in force before: the bootloader's vote. Its request still
 * stands in the command words of the slots, and the clocks are what it says (1987 MHz asked, the latency of level 4
 * measured). kern.pong_memvote_read=1 asks the hardware instead, once and before the first vote. Without either, off
 * votes level 4. Nothing below that is ever asked for with the high floor (kern.pong_memvote_floor=0).
 *
 * It fails closed: any request that is refused, or not answered in 100 ms, turns the service off, and nothing is sent again
 * until root writes the sysctl. A slot whose answer never came is left alone until the block shows that it is at rest. */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include <sys/kauth.h>
#include <sys/errno.h>
#include <sys/malloc.h>
#include <kern/clock.h>
#include <kern/kalloc.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <mach/vm_prot.h>
#include "PongAdrenoPower.h"
#include "PongHeat.h"
#include "PongMemPolicy.h"

extern vm_offset_t ml_io_map(vm_offset_t,vm_size_t);
extern vm_offset_t ml_io_map_with_prot(vm_offset_t,vm_size_t,vm_prot_t);
extern void IODelay(unsigned microseconds);
extern void IOSleep(unsigned milliseconds);
extern int pong_gpu_ld32(uintptr_t,uint32_t *);         // Nonzero: the bus refused it, and the kernel goes on
extern int pong_gpu_st32(uintptr_t,uint32_t);
extern bool pong_adsp_take_tcs(void);                   // Adsp.cpp: the one lease for the voting slots
extern bool pong_adsp_try_tcs(void);
extern void pong_adsp_drop_tcs(void);
extern unsigned pong_gpu_state(void),pong_touch_state(void);
extern const PongPowerTables *pong_gpu_power_table(void);
extern bool pong_panel_dark(void);
extern uint64_t pong_gpu_touch_at;                      // TouchReports.h: when a finger last reported
extern uint64_t pong_cpu_idle_mach(int cpu);            // sched_clutch.c
extern uint32_t pong_edge_frames;                       // sched_clutch.c: frames queued to the display
extern uint32_t pong_cpufreq_khz(unsigned domain);      // PongCpuFreq.c: 0 while the clocks are the firmware's

enum { CpuCount=8,WindowMs=8,QuietMs=20,DarkMs=100,TouchMs=1000,DiskMs=500,DiskWaitMs=500 };
enum { MessageRead=0x108,MessageWrite=0x10008,MessageAnswer=0x100,CommandDone=0x10100,TcsArm=1<<16,TcsGo=1<<24 };
enum { DbPhys=0x80860000,DbSize=0x20000 };
static const char *const bcm_name[PongMemBcms]={"SH0","MC0","ACV"};
static const char *const client_name[PongMemClients]={"cpu","ufs","iris","test"};

static LCK_GRP_DECLARE(memvote_group,"pong memvote");
static LCK_MTX_DECLARE(memvote_lock,&memvote_group);    // Everything in mv but the three words for pong_memvote_touch()
static struct {
    vm_offset_t read,write,db;
    struct pong_mem_bcm bcm[PongMemBcms];
    struct pong_mem_want want[PongMemClients];
    uint32_t base[PongMemBcms],word[PongMemBcms];       // To give back; in force now. Both without the commit bit
    uint32_t floor[PongMemBcms];                        // The idle GPU's row: what an idle phone needs without a disk
    bool words;                                         // base is what the firmware's request said
    bool ready,sent,asked,lost,refused;                 // cmd-db known; a vote went out; base is the hardware's answer; the slot
                                                        // below is not back; the bus refused a load or store since the last reset
    bool unsure;                                        // A request left and nobody knows whether it arrived: word is a guess
    bool alone;                                         // The last core of a deep sleep asks: it must not block
    struct { unsigned slot; bool fired; uint32_t irq,wait,answers,saved[PongMemBcms][3]; } tcs; // The last request, what to put back
    uint64_t latched,seen,again;                        // Requests proven by the interrupt bit, by the words, sent a second time
    int mode;
    const char *error;
    uint64_t sends,errors,times[PongMemLevels],ns[PongMemLevels];
    uint32_t status[PongMemBcms],us,longest;            // Of the last request: the hardware's word per command, time to the answer
    uint64_t at,idle[CpuCount];
    unsigned busy[PongCpuDomains];
    struct pong_cpu_screen screen;
    struct pong_mem_state state;
    struct pong_mem_now now;
    thread_t thread;
    uint32_t on,full,kick;                              // For the touch driver: policy runs, level is high enough, wake up
    uint64_t disk_at;                                   // For the disk driver: its last request
    uint32_t disk;                                      // and whether its vote is in force
} mv={.error="none"};
static struct pong_mem_rule rule=pong_mem_default;
static unsigned floor_low=PongMemDiskVotes,disk_busy,disk_waits,disk_late;   // kern.pong_memvote_floor; requests under way; waits for a vote, in vain
static unsigned fixed_level=1;

static uint32_t rsc_load(uint32_t at) {
    uint32_t v=~0u;
    if(!mv.refused && (!pong_mem_register(at,false) || !mv.read || pong_gpu_ld32(mv.read+at,&v)))mv.refused=true;
    return mv.refused?~0u:v;
}
static void rsc_store(uint32_t at,uint32_t v) {
    if(!mv.refused && (!pong_mem_register(at,true) || !mv.write || pong_gpu_st32(mv.write+at,v)))mv.refused=true;
}
static void rsc_set(uint32_t at,uint32_t v) {           // and see it there
    rsc_store(at,v);
    for(unsigned n=0;!mv.refused && rsc_load(at)!=v;n++) {
        if(n==50)mv.refused=true;
        IODelay(2);
    }
}

/* When is a request over? The slot idle and all commands "done" is not enough: the words of the request before it look the
 * same, and a thread that loses the CPU right behind the trigger never sees the slot busy (seen after 1731 requests).
 * The proof is the one that Linux goes by in tcs_tx_done(): with the slot's bit in IRQ_ENABLE, a completion sets its bit in
 * IRQ_STATUS, and that stays until it is acknowledged. So the bit is seen clear before the trigger and set after it. With the
 * bit in IRQ_ENABLE off, IRQ_STATUS says nothing (seen on the phone). The interrupt itself reaches
 * nobody: ArmCpu.cpp turns off all lines of the GIC at boot and nobody has asked for this one, SPI 5. */
static bool rsc_rest(void) {                            // Idle and done: over, or not begun
    bool all=rsc_load(pong_tcs(mv.tcs.slot,PongTcsIdle))!=0;
    for(unsigned n=0;n<PongMemBcms;n++) {
        mv.status[n]=rsc_load(pong_tcs_command(mv.tcs.slot,n,PongTcsStatus));
        if((mv.tcs.answers>>n&1) && (mv.status[n]&CommandDone)!=CommandDone)all=false;
    }
    return all && !mv.refused;
}
/* Up to 100 ms, 0.5 of them closely. seen: the words did not say "done" before, so that they do now is as good as the bit. */
static bool rsc_wait(bool seen) {
    for(unsigned n=0;n<350 && !mv.refused;n++) {
        if(!rsc_rest())seen=true;
        else {
            const bool latched=rsc_load(PongRscPending)>>mv.tcs.slot&1;
            if((latched || seen) && !mv.refused) {
                (*(latched?&mv.latched:&mv.seen))++;
                return true;
            }
        }
        if(n<250)IODelay(2);
        else if(mv.alone)IODelay(1000);
        else IOSleep(1);
    }
    return false;
}
/* The slot as it was found, in the order of tcs_tx_done(): trigger, mode, commands, acknowledge. From then on nothing can leave
 * it, also not a trigger that was never taken. False: it stays ours and nobody uses it until this has worked. */
static bool rsc_restore(void) {
    const unsigned slot=mv.tcs.slot;
    const uint32_t bit=1u<<slot;
    mv.refused=false;
    if(mv.tcs.fired)rsc_set(pong_tcs(slot,PongTcsControl),TcsArm);
    rsc_set(pong_tcs(slot,PongTcsControl),0);
    rsc_set(pong_tcs(slot,PongTcsEnable),0);
    if(!rsc_load(pong_tcs(slot,PongTcsIdle)))mv.refused=true;           // It left at the last moment
    if(mv.tcs.fired)rsc_store(PongRscAck,bit);
    for(unsigned n=0;n<PongMemBcms;n++)
        for(unsigned r=0;r<3;r++)rsc_set(pong_tcs_command(slot,n,PongTcsMessage+4*r),mv.tcs.saved[n][r]);
    rsc_set(pong_tcs(slot,PongTcsWait),mv.tcs.wait);
    rsc_set(PongRscIrq,(rsc_load(PongRscIrq)&~bit)|(mv.tcs.irq&bit));
    return !(mv.lost=mv.refused);
}
static const char not_taken[]="trigger not taken";

/* One request in one slot, up to three commands: every staged word read back, the slot left as found. Returns why not.
 * With answer: no votes, but the question what we have voted there. */
static const char *rsc_run(const uint32_t address[],const uint32_t data[],unsigned count,uint32_t *answer) {
    mv.refused=mv.tcs.fired=false;
    const uint32_t pending=rsc_load(PongRscPending);
    unsigned slot=PongRscSlots;
    for(unsigned i=0;i<PongRscSlots;i++) {
        const uint32_t idle=rsc_load(pong_tcs(i,PongTcsIdle)),control=rsc_load(pong_tcs(i,PongTcsControl)),on=rsc_load(pong_tcs(i,PongTcsEnable));
        if(mv.refused)return "load refused";
        if(!idle || idle==~0u || (control&TcsGo))return "another request is in flight";
        if(!(pending>>i&1) && !control && !on)slot=i;
    }
    if(slot==PongRscSlots)return "no free slot";
    const uint32_t bit=1u<<slot;
    uint32_t message[PongMemBcms];
    mv.tcs.slot=slot;
    mv.tcs.irq=rsc_load(PongRscIrq);
    mv.tcs.wait=rsc_load(pong_tcs(slot,PongTcsWait));
    mv.tcs.answers=0;
    for(unsigned n=0;n<PongMemBcms;n++)
        for(unsigned r=0;r<3;r++)mv.tcs.saved[n][r]=rsc_load(pong_tcs_command(slot,n,PongTcsMessage+4*r));
    if(mv.refused || mv.tcs.irq==~0u || mv.tcs.wait==~0u)return "load refused";

    // As Linux: only a word that commits is answered and waited for
    for(unsigned n=0;n<count;n++) {
        message[n]=answer?MessageRead:data[n]&PONG_MEM_COMMIT?MessageWrite|MessageAnswer:MessageWrite;
        if(message[n]&MessageAnswer)mv.tcs.answers|=1u<<n;
    }
    rsc_set(PongRscIrq,mv.tcs.irq|bit);
    rsc_store(PongRscAck,bit);                          // In case an older completion shows now
    for(unsigned n=0;n<count;n++) {
        rsc_set(pong_tcs_command(slot,n,PongTcsMessage),message[n]);
        rsc_set(pong_tcs_command(slot,n,PongTcsAddress),address[n]);
        if(!answer)rsc_set(pong_tcs_command(slot,n,PongTcsData),data[n]);
    }
    rsc_set(pong_tcs(slot,PongTcsWait),mv.tcs.answers);
    rsc_set(pong_tcs(slot,PongTcsEnable),(1u<<count)-1);
    // The complete request once more before it can leave
    bool staged=!(rsc_load(PongRscPending)&bit),over=false;
    for(unsigned n=0;n<count;n++)
        if(rsc_load(pong_tcs_command(slot,n,PongTcsMessage))!=message[n] || rsc_load(pong_tcs_command(slot,n,PongTcsAddress))!=address[n] ||
           (!answer && rsc_load(pong_tcs_command(slot,n,PongTcsData))!=data[n]))staged=false;
    if(staged)rsc_set(pong_tcs(slot,PongTcsControl),TcsArm);
    const bool seen=!rsc_rest();
    if(staged && !mv.refused) {
        const uint64_t start=mach_absolute_time();
        uint64_t ns=0;
        mv.tcs.fired=true;
        rsc_store(pong_tcs(slot,PongTcsControl),TcsArm|TcsGo);
        over=rsc_wait(seen);
        absolutetime_to_nanoseconds(mach_absolute_time()-start,&ns);
        mv.us=(uint32_t)(ns/1000);
        if(mv.us>mv.longest)mv.longest=mv.us;
        if(!over && (mv.refused || !rsc_rest())) {
            mv.lost=true;                               // It may still arrive: nobody touches this slot before it rests
            return "no answer, slot kept, 0 tries to get it back";
        }
        for(unsigned n=0;over && answer && n<count;n++)answer[n]=rsc_load(pong_tcs_command(slot,n,PongTcsAnswer));
    }
    // Put the slot back, also when nothing left
    const bool failed=mv.refused;
    if(!rsc_restore())return "slot not restored, 0 tries again";
    return failed || !mv.tcs.fired?"request not staged":over?NULL:not_taken;
}
/* The GPU and touch drivers vote without the lease while they start. The switches ask here first: too early is no fault. */
static bool rsc_settled(void) {return pong_gpu_state()==5 && pong_touch_state()==208;}
/* After a lost request. Linux gives such a slot back when the interrupt comes late; here root's 0 looks again, for as long as
 * after a trigger. What the request did is not known, so the next vote is sent in any case. */
static void rsc_reclaim(void) {
    if(!rsc_settled() || !pong_adsp_take_tcs())return;
    mv.refused=false;
    if(!mv.tcs.fired || rsc_wait(false) || rsc_rest())rsc_restore();
    pong_adsp_drop_tcs();
}
static const char *rsc_leased(const uint32_t address[],const uint32_t data[],unsigned count,uint32_t *answer) {
    if(mv.lost)return mv.error;
    if(!rsc_settled())return "GPU or touch not settled";
    if(!mv.write && !(mv.write=ml_io_map(PongRscPhys,PongRscSize)))return "map";
    if(!pong_adsp_take_tcs())return "voting slots held by another driver";
    const char *why=rsc_run(address,data,count,answer);
    pong_adsp_drop_tcs();
    return why;
}
static const char *memvote_send(const uint32_t word[PongMemBcms]) {
    uint32_t address[PongMemBcms],data[PongMemBcms];
    pong_mem_commands(mv.bcm,word,address,data);
    mv.tcs.fired=false;
    const char *why=rsc_leased(address,data,PongMemBcms,NULL);
    if(why==not_taken) {                                // A vote is a state, not a step: the same words again do no harm
        mv.again++;
        why=rsc_leased(address,data,PongMemBcms,NULL);
    }
    if(why) {
        if(mv.tcs.fired)mv.unsure=true;
        return why;
    }
    for(unsigned i=0;i<PongMemBcms;i++)mv.word[i]=word[i];
    mv.sent=true;
    mv.unsure=false;
    mv.sends++;
    return NULL;
}

/* The bootloader's last request, if it still stands in the slots and asks for something between the floor and the top. */
static void memvote_words(void) {
    uint32_t found[PongMemBcms]={0,0,0};
    const unsigned commands=rsc_load(PongRscCaps)>>27;
    for(unsigned slot=0;slot<PongRscSlots;slot++)
        for(unsigned n=0;n<commands && n<PongRscCommands;n++) {
            const uint32_t address=rsc_load(pong_tcs_command(slot,n,PongTcsAddress)),w=rsc_load(pong_tcs_command(slot,n,PongTcsData))&~PONG_MEM_COMMIT;
            for(unsigned i=0;i<PongMemBcms;i++)
                if(address==mv.bcm[i].address && (w&PONG_MEM_VALID) && !(w>>31 || (w>>28&1)) && pong_mem_peak(w)>pong_mem_peak(found[i]))found[i]=w;
        }
    if(mv.refused)return;
    for(unsigned i=0;i<2;i++) {
        const uint32_t top=pong_mem_units(&mv.bcm[i],pong_mem_node[i].top,pong_mem_node[i].bytes);
        if(pong_mem_peak(found[i])<pong_mem_peak(mv.floor[i]) || pong_mem_peak(found[i])>top || pong_mem_average(found[i])>top)return;
    }
    if(pong_mem_peak(found[PongMemAcv])!=PongMemAcvOn)return;
    for(unsigned i=0;i<PongMemBcms;i++)mv.base[i]=found[i];
    mv.words=true;
}
/* Loads only: the voting block is the one we know, the three resources of cmd-db, and our arithmetic gives the same words
 * for the GPU's rows as the table that its controller works with. */
static const char *memvote_look(void) {
    const PongPowerTables *gpu=pong_gpu_power_table();
    PongPowerInputs in;
    if(mv.ready)return NULL;
    if(!gpu)return "GPU not up";
    if(!mv.read && !(mv.read=ml_io_map_with_prot(PongRscPhys,PongRscSize,VM_PROT_READ)))return "map";
    mv.refused=false;
    const uint32_t version=rsc_load(PongRscVersion),caps=rsc_load(PongRscCaps);
    if(mv.refused)return "load refused";
    if(version!=0x20700 || (caps>>12&63)<8 || caps>>27<PongMemBcms || caps>>27>PongRscCommands)return "unknown voting block";

    if(!mv.db)mv.db=ml_io_map_with_prot(DbPhys,DbSize,VM_PROT_READ);
    uint32_t *copy=mv.db?kalloc_data(DbSize,Z_WAITOK):NULL;
    if(!copy)return "map";
    const char *why=NULL;
    for(unsigned i=0;i<DbSize/4 && !why;i++)if(pong_gpu_ld32(mv.db+4*i,&copy[i]))why="load refused";
    if(!why && PongAdrenoReadPowerInputs((const uint8_t *)copy,DbSize,0x07030002,&in))why="cmd-db";
    const PongPowerResource *const from[PongMemBcms]={&in.sh0,&in.mc0,&in.acv};
    for(unsigned i=0;i<PongMemBcms && !why;i++) {
        const uint8_t *aux=from[i]->aux;
        if(from[i]->bytes!=8) {why="cmd-db";break;}
        mv.bcm[i]=(struct pong_mem_bcm){.address=from[i]->address,.unit=aux[0]|(uint32_t)aux[1]<<8|(uint32_t)aux[2]<<16|(uint32_t)aux[3]<<24,
            .width=(uint16_t)(aux[4]|aux[5]<<8),.vcd=aux[6]};
        if(i!=PongMemAcv && (!mv.bcm[i].unit || !mv.bcm[i].width))why="cmd-db";
        for(unsigned j=0;j<i;j++)if(mv.bcm[j].address==mv.bcm[i].address)why="cmd-db";
        if(gpu->bandwidth[23+i]!=mv.bcm[i].address)why="GPU table";
    }
    kfree_data(copy,DbSize);
    if(PongAdrenoDdrBandwidth[2]!=PongMemFloor || PongAdrenoDdrBandwidth[PongAdrenoBandwidthCount-1]!=pong_mem_node[PongMemMc0].top)why="GPU table";
    for(unsigned row=0;row<PongAdrenoBandwidthCount && !why;row++) {
        const struct pong_mem_want want[PongMemClients]={[PongMemTest]={0,PongAdrenoDdrBandwidth[row],PongAdrenoDdrBandwidth[row]}};
        const uint32_t none[PongMemBcms]={0,0,0};
        uint32_t word[PongMemBcms];
        pong_mem_aggregate(mv.bcm,want,none,word);
        for(unsigned i=0;i<PongMemBcms;i++)if((gpu->bandwidth[31+8*row+i]&~PONG_MEM_COMMIT)!=word[i])why="GPU table";
        if(row==2)for(unsigned i=0;i<PongMemBcms;i++)mv.base[i]=mv.floor[i]=word[i];
    }
    if(!why) {                                          // The firmware's vote is about level 4. Used if its words are gone
        const struct pong_mem_want want[PongMemClients]={[PongMemTest]=pong_mem_level[4]};
        pong_mem_aggregate(mv.bcm,want,mv.floor,mv.base);
    }
    if(!why)memvote_words();
    mv.ready=!why;
    return why;
}
/* What this processor asks of the power controller now, for any of its resources (PongSleepVotes.c). alone: by the last core before a deep sleep,
 * with interrupts masked. A thread that has lost its core in the middle of a request holds the lease, and then there is no answer. 0 done. */
int pong_memvote_held(const uint32_t *address,uint32_t *value,unsigned count,bool alone);
int pong_memvote_held(const uint32_t *address,uint32_t *value,unsigned count,bool alone) {
    const char *why=NULL;
    if(alone && (mv.lost || !mv.ready || !mv.write || !pong_adsp_try_tcs()))return EBUSY;
    if(!alone) {lck_mtx_lock(&memvote_lock);why=memvote_look();}
    mv.alone=alone;
    for(unsigned i=0;i<count && !why;i+=PongMemBcms) {
        const unsigned n=count-i<PongMemBcms?count-i:PongMemBcms;
        for(unsigned tries=0;!tries || (tries<3 && why==not_taken);tries++)
            why=alone?rsc_run(address+i,NULL,n,value+i):rsc_leased(address+i,NULL,n,value+i);
    }
    mv.alone=false;
    if(alone)pong_adsp_drop_tcs();
    else lck_mtx_unlock(&memvote_lock);
    return why?EIO:0;
}
/* The sum of all requests, if it is not in force already. Trouble turns the service off. With the high floor never less than the
 * firmware did. This UFS link loses frames in burst reads when DRAM is slow (Linux patch 0154), and one error stops Data until
 * reboot: with the low floor pong_memvote_disk waits. */
static const char *memvote_apply(void) {
    uint32_t word[PongMemBcms];
    bool same=!mv.unsure;
    pong_mem_aggregate(mv.bcm,mv.want,floor_low && mv.mode==1?mv.floor:mv.base,word);
    for(unsigned i=0;i<PongMemBcms;i++)if(word[i]!=(mv.sent?mv.word:mv.base)[i])same=false;
    if(same)return NULL;
    const char *why=memvote_send(word);
    if(why) {
        mv.errors++;
        mv.error=why;
        const bool low=floor_low && mv.mode==1;
        mv.mode=0;
        if(low && !mv.lost)(void)memvote_send(mv.base);  // The low floor must not stay when nobody is left to raise it
        __atomic_store_n(&mv.on,0u,__ATOMIC_SEQ_CST);
        thread_wakeup((event_t)&mv.disk);               // Whoever waits for the disk's vote goes on without it
    }
    return why;
}
static bool memvote_owed(void) {
    if(mv.unsure)return true;
    for(unsigned i=0;i<PongMemBcms;i++)if(mv.sent && mv.word[i]!=mv.base[i])return true;
    return false;
}
/* Off, or an attempt to get there that root asked for. */
static int memvote_off(void) {
    mv.mode=0;
    mv.want[PongMemCpu]=mv.want[PongMemTest]=pong_mem_level[0];
    mv.state=(struct pong_mem_state){0};
    __atomic_store_n(&mv.disk,0u,__ATOMIC_SEQ_CST);
    if(__atomic_load_n(&mv.disk_at,__ATOMIC_SEQ_CST))mv.want[PongMemUfs]=pong_mem_level[0];
    if(mv.lost)rsc_reclaim();
    const bool lost=mv.lost;
    const char *why=lost?mv.error:memvote_owed()?memvote_send(mv.base):NULL;
    if(why && !lost)mv.errors++;
    mv.error=why?why:"none";
    __atomic_store_n(&mv.on,0u,__ATOMIC_SEQ_CST);       // Only now: until here the vote in force may be the low floor
    thread_wakeup((event_t)&mv.disk);
    return why?EIO:0;
}

static void memvote_level(unsigned client,unsigned level) {
    mv.want[client]=pong_mem_level[level];
    mv.times[level]++;
}
static void memvote_measure(uint64_t now) {
    const uint64_t window=now-mv.at;
    uint64_t ns;
    absolutetime_to_nanoseconds(window,&ns);
    if(ns<2*NSEC_PER_MSEC)return;       // Woken by a finger right after a window: this thread itself would be most of the load
    mv.at=now;
    mv.ns[mv.state.level]+=ns;
    mv.now.need=0;
    for(unsigned d=0;d<PongCpuDomains;d++) {
        const uint32_t khz=pong_cpufreq_khz(d);
        mv.busy[d]=0;
        for(unsigned c=pong_cpu_domain[d].first;c<pong_cpu_domain[d].first+pong_cpu_domain[d].cores;c++) {
            const uint64_t idle=pong_cpu_idle_mach((int)c);
            const unsigned busy=pong_cpu_busy(window,mv.idle[c],idle);
            mv.idle[c]=idle;
            if(busy>mv.busy[d])mv.busy[d]=busy;
        }
        const unsigned need=pong_mem_need(d,khz?khz:pong_cpu_domain[d].cap_khz,mv.busy[d]);
        if(need>mv.now.need)mv.now.need=need;
    }
}
/* The disk's vote: the one of Linux at HS-G4, from its first request until half a second after its last one. True: changed. */
static bool memvote_disk_recent(void) {
    if(__atomic_load_n(&disk_busy,__ATOMIC_SEQ_CST))return true;    // The chip may take a second for one command
    const uint64_t at=__atomic_load_n(&mv.disk_at,__ATOMIC_SEQ_CST),now=mach_absolute_time();
    uint64_t ns;
    absolutetime_to_nanoseconds(at && now>at?now-at:0,&ns);
    return at && ns<(uint64_t)DiskMs*NSEC_PER_MSEC;
}
static bool memvote_disk(void) {
    const bool was=mv.disk,recent=memvote_disk_recent();
    if(was==recent)return false;
    if(was) {
        __atomic_store_n(&mv.disk,0u,__ATOMIC_SEQ_CST);
        if(memvote_disk_recent()) {                     // A request came in between and has still been told "in force", or waits
            __atomic_store_n(&mv.disk,1u,__ATOMIC_SEQ_CST);
            thread_wakeup((event_t)&mv.disk);
            return false;
        }
    }
    mv.want[PongMemUfs]=was?pong_mem_level[0]:(struct pong_mem_want){0,PongMemDiskPeak,PongMemDiskPeak};
    return true;
}
/* Before the floor may go down: the disk's vote as if a request had just come. One may be under way that did not wait. */
static void memvote_disk_first(void) {
    mv.want[PongMemUfs]=(struct pong_mem_want){0,PongMemDiskPeak,PongMemDiskPeak};
}
/* A hot phone (PongHeat.c) gets level 5, then 4. For the CPU's side only: the disk's vote has to stay, and the GPU's own memory
 * vote follows its clock, which is limited in its own way. */
static unsigned memvote_hot(void) {
    static const uint32_t clock[PongMemLevels]={0,547,768,1555,2092,2736,3196};
    return PongMemLevels-1-pong_heat_cap(PongHeatMem,clock,PongMemLevels-1);
}
// One window: measure, decide, ask. Returns the length of the next one in ms, 0 when it stopped.
static unsigned memvote_step(void) {
    const uint64_t now=mach_absolute_time(),touched=__atomic_load_n(&pong_gpu_touch_at,__ATOMIC_RELAXED);
    uint64_t ns,age;
    memvote_measure(now);
    absolutetime_to_nanoseconds(now,&ns);
    mv.now.us=ns/1000;
    absolutetime_to_nanoseconds(touched && now>touched?now-touched:0,&age);
    mv.now.touch=touched && age<(uint64_t)TouchMs*NSEC_PER_MSEC;
    mv.now.frames=pong_cpu_moving(&mv.screen,mv.now.us,__atomic_load_n(&pong_edge_frames,__ATOMIC_RELAXED));
    const bool film=pong_cpu_film(&mv.screen,mv.now.us,mv.now.frames,touched?age/NSEC_PER_MSEC:UINT64_MAX) && rule.film;
    if(film)mv.now.frames=false;                        // what it needs is measured; in windows as long as its frames
    mv.now.dark=pong_panel_dark();
    mv.now.hot=memvote_hot();
    const unsigned was=mv.state.level,level=pong_mem_next(&mv.state,&rule,&mv.now);
    __atomic_store_n(&mv.full,level>=rule.touch || level+mv.now.hot==PongMemLevels-1 || mv.now.dark,__ATOMIC_RELAXED);
    const bool disk=memvote_disk();
    if(level!=was)memvote_level(PongMemCpu,level);
    if((level!=was || disk) && memvote_apply())return 0;
    if(disk && mv.want[PongMemUfs].dram) {
        __atomic_store_n(&mv.disk,1u,__ATOMIC_SEQ_CST);
        thread_wakeup((event_t)&mv.disk);
    }
    return mv.now.dark?DarkMs:film?PongFilmMs:level?WindowMs:QuietMs;
}
static void memvote_worker(void *arg,wait_result_t result) {
#pragma unused(arg,result)
    for(;;) {
        lck_mtx_lock(&memvote_lock);
        const unsigned ms=mv.mode==1?memvote_step():0;
        lck_mtx_unlock(&memvote_lock);
        if(ms)assert_wait_timeout((event_t)&mv.kick,THREAD_UNINT,ms,NSEC_PER_MSEC);
        else assert_wait((event_t)&mv.kick,THREAD_UNINT);       // Off or fixed: sleeps until the next start
        if(__atomic_exchange_n(&mv.kick,0u,__ATOMIC_SEQ_CST))clear_wait(current_thread(),THREAD_AWAKENED);
        else thread_block(THREAD_CONTINUE_NULL);
    }
}
static void memvote_kick(void) {
    __atomic_store_n(&mv.kick,1u,__ATOMIC_SEQ_CST);
    thread_wakeup((event_t)&mv.kick);
}
void pong_memvote_touch(void) {
    if(__atomic_load_n(&mv.on,__ATOMIC_RELAXED) && !__atomic_load_n(&mv.full,__ATOMIC_RELAXED))memvote_kick();
}
static bool memvote_disk_fast(void) {
    return !__atomic_load_n(&mv.on,__ATOMIC_RELAXED) || __atomic_load_n(&mv.disk,__ATOMIC_SEQ_CST);
}
bool pong_memvote_disk(void) {
    __atomic_fetch_add(&disk_busy,1u,__ATOMIC_SEQ_CST);
    __atomic_store_n(&mv.disk_at,mach_absolute_time(),__ATOMIC_SEQ_CST);
    if(memvote_disk_fast())return true;
    memvote_kick();
    if(!__atomic_load_n(&floor_low,__ATOMIC_RELAXED))return false;
    __atomic_fetch_add(&disk_waits,1u,__ATOMIC_RELAXED);
    for(unsigned i=0;i<DiskWaitMs/10;i++) {
        assert_wait_timeout((event_t)&mv.disk,THREAD_UNINT,10,NSEC_PER_MSEC);
        if(memvote_disk_fast())clear_wait(current_thread(),THREAD_AWAKENED);
        else thread_block(THREAD_CONTINUE_NULL);
        if(memvote_disk_fast())return true;
    }
    __atomic_fetch_add(&disk_late,1u,__ATOMIC_RELAXED);
    return false;
}
void pong_memvote_ufs_done(void) {
    __atomic_store_n(&mv.disk_at,mach_absolute_time(),__ATOMIC_SEQ_CST);
    __atomic_fetch_sub(&disk_busy,1u,__ATOMIC_SEQ_CST);
}
int pong_memvote_set(unsigned client,uint32_t avg_kbps,uint32_t peak_kbps) {
    if(client>=PongMemClients)return EINVAL;
    lck_mtx_lock(&memvote_lock);
    mv.want[client]=(struct pong_mem_want){avg_kbps,peak_kbps,peak_kbps};
    const int rc=mv.lost?EIO:!mv.mode?ENXIO:memvote_apply()?EIO:0;
    lck_mtx_unlock(&memvote_lock);
    return rc;
}

static int sysctl_pong_memvote SYSCTL_HANDLER_ARGS {
#pragma unused(arg1,arg2)
    if(!kauth_cred_issuser(kauth_cred_get()))return EPERM;
    int mode=mv.mode,rc=sysctl_handle_int(oidp,&mode,0,req);
    if(rc || !req->newptr)return rc;
    if(mode<0 || mode>2)return EINVAL;
    lck_mtx_lock(&memvote_lock);
    if(!mode)rc=memvote_off();
    else if(!rsc_settled())rc=EBUSY;                    // At boot. May be tried again
    else {
        const char *why=mv.lost || strcmp(mv.error,"none")?mv.error:memvote_look();
        if(!why && !mv.thread && kernel_thread_start(memvote_worker,NULL,&mv.thread)!=KERN_SUCCESS) {mv.thread=NULL;why="thread";}
        if(why) {
            mv.error=why;
            rc=EIO;
        } else {
            mv.want[PongMemCpu]=mv.want[PongMemTest]=pong_mem_level[0];
            mv.state=(struct pong_mem_state){0};
            mv.at=mach_absolute_time();
            for(int c=0;c<CpuCount;c++)mv.idle[c]=pong_cpu_idle_mach(c);
            mv.screen=(struct pong_cpu_screen){.seen=__atomic_load_n(&pong_edge_frames,__ATOMIC_RELAXED)};
            mv.mode=mode;
            if(mode==2)memvote_level(PongMemTest,fixed_level);
            __atomic_store_n(&mv.full,0u,__ATOMIC_RELAXED);
            if(mode==1) {
                if(floor_low)memvote_disk_first();
                __atomic_store_n(&mv.on,1u,__ATOMIC_SEQ_CST);
            }
            if(memvote_apply())rc=EIO;
            else {
                __atomic_store_n(&mv.disk,mode==1 && floor_low,__ATOMIC_SEQ_CST);
                if(mode!=1)__atomic_store_n(&mv.on,0u,__ATOMIC_SEQ_CST);     // The vote is the firmware's or more again
                thread_wakeup((event_t)&mv.disk);
                memvote_kick();
            }
        }
    }
    lck_mtx_unlock(&memvote_lock);
    return rc;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_memvote, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_memvote, "I", "Memory clock vote of the CPU's side: 0 none, as at boot, 1 by load, 2 the level of pong_memvote_level");

static int sysctl_pong_memvote_floor SYSCTL_HANDLER_ARGS {
#pragma unused(arg1,arg2)
    if(!kauth_cred_issuser(kauth_cred_get()))return EPERM;
    int low=(int)floor_low,rc=sysctl_handle_int(oidp,&low,0,req);
    if(rc || !req->newptr)return rc;
    if(low!=0 && low!=1)return EINVAL;
    lck_mtx_lock(&memvote_lock);
    if(low!=(int)floor_low && mv.mode==1) {
        memvote_disk_first();
        if(memvote_apply())rc=EIO;
        else {
            __atomic_store_n(&mv.disk,1u,__ATOMIC_SEQ_CST);
            thread_wakeup((event_t)&mv.disk);
        }
    }
    if(!rc)__atomic_store_n(&floor_low,(unsigned)low,__ATOMIC_SEQ_CST);     // The next step goes there
    lck_mtx_unlock(&memvote_lock);
    return rc;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_memvote_floor, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_memvote_floor, "I", "Lowest memory clock vote: 0 the firmware's, 1 547 MHz, and the disk waits for its own vote");

/* Ask the hardware for the votes that the firmware left. BCMs are not known to answer that, so the answer has to prove
 * itself: vote (never less than either the answer or the idle GPU's row) and ask again. Only if that comes back is the first
 * answer the truth, then it is what off gives back, from now on and at the end of this. */
static const char *memvote_ask(void) {
    uint32_t was[PongMemBcms],raised[PongMemBcms],now;
    const char *why=NULL;
    for(unsigned i=0;i<PongMemBcms && !why;i++)why=rsc_leased(&mv.bcm[i].address,NULL,1,&was[i]);
    if(why)return why;
    for(unsigned i=0;i<PongMemBcms;i++) {
        if(was[i]>>31 || (was[i]>>28&1))return "a vote does not read as one";
        was[i]=pong_mem_word(pong_mem_average(was[i]),pong_mem_peak(was[i]));
        const uint32_t x=pong_mem_average(was[i]),y=pong_mem_peak(was[i]),floor=pong_mem_peak(mv.base[i]);
        raised[i]=pong_mem_word(x,i==PongMemAcv?y|floor:y>floor?y:floor);
    }
    if((why=memvote_send(raised)))return why;
    bool truth=true;
    for(unsigned i=0;i<PongMemBcms;i++) {
        if((why=rsc_leased(&mv.bcm[i].address,NULL,1,&now)))return why;
        if(now>>31 || (now>>28&1) || pong_mem_word(pong_mem_average(now),pong_mem_peak(now))!=raised[i])truth=false;
    }
    if(truth) {
        for(unsigned i=0;i<PongMemBcms;i++)mv.base[i]=was[i];
        mv.asked=true;
    }
    if((why=memvote_send(mv.base)))return why;
    return truth?NULL:"votes do not read back";
}
static int sysctl_pong_memvote_read SYSCTL_HANDLER_ARGS {
#pragma unused(arg1,arg2)
    if(!kauth_cred_issuser(kauth_cred_get()))return EPERM;
    int value=mv.asked,rc=sysctl_handle_int(oidp,&value,0,req);
    if(rc || !req->newptr)return rc;
    if(value!=1)return EINVAL;
    lck_mtx_lock(&memvote_lock);
    if(mv.mode || mv.sent || mv.asked || !rsc_settled())rc=EBUSY;     // The firmware's votes are gone, or known; or it is too early
    else {
        const char *why=mv.lost || strcmp(mv.error,"none")?mv.error:memvote_look();
        if(!why && (why=memvote_ask()))mv.errors++;
        if(why) {
            mv.error=why;
            rc=EIO;
        }
    }
    lck_mtx_unlock(&memvote_lock);
    return rc;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_memvote_read, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_memvote_read, "I", "Write 1 before the first start: ask for the firmware's votes, for off to give them back. 1 when known");

// Loads only, also while the service is off.
static int sysctl_pong_memvote_stats SYSCTL_HANDLER_ARGS {
#pragma unused(oidp,arg1,arg2)
    enum { size=4096 };
    if(!kauth_cred_issuser(kauth_cred_get()))return EPERM;
    if(req->newptr)return EPERM;
    if(!req->oldptr)return SYSCTL_OUT(req,NULL,size);
    char *text=kalloc_data(size,Z_WAITOK|Z_ZERO);
    if(!text)return ENOMEM;
    lck_mtx_lock(&memvote_lock);
    const char *look=memvote_look();
    size_t used=scnprintf(text,size,"mode=%d error=\"%s\" look=\"%s\" errors=%llu sends=%llu base=%s owed=%d\n",mv.mode,mv.error,look?look:"ok",mv.errors,
        mv.sends,mv.asked?"hardware":mv.words?"firmware":"level 4",memvote_owed());
    used+=scnprintf(text+used,size-used,"level=%u need=%u touch=%d moving=%d dark=%d hot=%u busy A510=%u A710=%u X2=%u permille\n",mv.state.level,mv.now.need,
        mv.now.touch,mv.now.frames,mv.now.dark,mv.now.hot,mv.busy[0],mv.busy[1],mv.busy[2]);
    used+=scnprintf(text+used,size-used,"last request answered in %u us, longest %u us, status %x %x %x, proven by interrupt=%llu words=%llu again=%llu lost=%d\n",
        mv.us,mv.longest,mv.status[0],mv.status[1],mv.status[2],mv.latched,mv.seen,mv.again,mv.lost);
    for(unsigned i=0;look==NULL && i<PongMemBcms;i++) {
        const uint32_t w=mv.sent?mv.word[i]:0;
        used+=scnprintf(text+used,size-used,"%s address=%x unit=%u width=%u domain=%u sent=%08x avg=%u peak=%u base=%08x left:",bcm_name[i],mv.bcm[i].address,
            mv.bcm[i].unit,mv.bcm[i].width,mv.bcm[i].vcd,w,pong_mem_average(w),pong_mem_peak(w),mv.base[i]);
        // What earlier owners left in the command words, the firmware first of all: a hint at its last vote, no more
        mv.refused=false;
        const unsigned commands=rsc_load(PongRscCaps)>>27;
        for(unsigned slot=0;slot<PongRscSlots;slot++)
            for(unsigned n=0;n<commands && n<PongRscCommands && !mv.refused;n++)
                if(rsc_load(pong_tcs_command(slot,n,PongTcsAddress))==mv.bcm[i].address)
                    used+=scnprintf(text+used,size-used," %u.%u=%08x",slot,n,rsc_load(pong_tcs_command(slot,n,PongTcsData)));
        used+=scnprintf(text+used,size-used,"\n");
    }
    for(unsigned c=0;c<PongMemClients;c++)
        used+=scnprintf(text+used,size-used,"%s avg=%u cache=%u dram=%u kB/s\n",client_name[c],mv.want[c].average,mv.want[c].cache,mv.want[c].dram);
    used+=scnprintf(text+used,size-used,"floor=%u disk: under way=%u in force=%u waits=%u late=%u\n",floor_low,disk_busy,mv.disk,disk_waits,disk_late);
    used+=scnprintf(text+used,size-used,"level:dram_mhz:times:ms");
    for(unsigned l=0;l<PongMemLevels;l++)
        used+=scnprintf(text+used,size-used," %u:%u:%llu:%llu",l,pong_mem_level[l].dram/4000,mv.times[l],mv.ns[l]/NSEC_PER_MSEC);
    used+=scnprintf(text+used,size-used,"\n");
    lck_mtx_unlock(&memvote_lock);
    const int rc=SYSCTL_OUT(req,text,used+1);
    kfree_data(text,size);
    return rc;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_memvote_stats, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_memvote_stats, "A", "Memory votes: last request and answer, errors, clients, count per level; reads only");

static const struct { unsigned *value,most; } memvote_knob[]={
    {&fixed_level,PongMemLevels-1},{&rule.touch,PongMemLevels-1},{&rule.frames,PongMemLevels-1},{&rule.hold,5000},{&rule.film,1},
};
static int sysctl_pong_memvote_knob SYSCTL_HANDLER_ARGS {
#pragma unused(arg1)
    if(!kauth_cred_issuser(kauth_cred_get()))return EPERM;
    int value=(int)*memvote_knob[arg2].value;
    int rc=sysctl_handle_int(oidp,&value,0,req);
    if(rc || !req->newptr)return rc;
    if(value<0 || value>(int)memvote_knob[arg2].most)return EINVAL;
    lck_mtx_lock(&memvote_lock);
    *memvote_knob[arg2].value=(unsigned)value;
    if(!arg2 && mv.mode==2) {
        memvote_level(PongMemTest,fixed_level);
        if(memvote_apply())rc=EIO;
    }
    lck_mtx_unlock(&memvote_lock);
    return rc;
}
#define KNOB(name,i,help) \
    SYSCTL_PROC(_kern, OID_AUTO, name, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, i, sysctl_pong_memvote_knob, "I", help)
KNOB(pong_memvote_level,0,"Level for pong_memvote=2: 0 none, 1 to 6 for 547, 768, 1555, 2092, 2736, 3196 MHz");
KNOB(pong_memvote_touch,1,"Lowest level with a finger on the glass and for a second after it");
KNOB(pong_memvote_frames,2,"Lowest level while the screen moves without a finger");
KNOB(pong_memvote_film,4,"1: that level is not for a film, 0: it is");
KNOB(pong_memvote_hold_ms,3,"Time without need before the level comes down");
