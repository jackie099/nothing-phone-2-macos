// SPDX-License-Identifier: BSD-2-Clause-Patent
// The votes of a deep sleep (PongSleepVotes.h), for PongSleep.cpp: written by the last core with interrupts masked, taken out again right after the wake.
//   kern.pong_sleep_votes       which are given up in a sleep: 1 the buses with the memory, 2 the rails, 4 those of the display. 0 none (default)
//   kern.pong_sleep_votes_list  what we ask for now, and what the last sleep asked for
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include <sys/kauth.h>
#include <sys/errno.h>
#include <kern/locks.h>
#include <kern/kalloc.h>
#include <mach/vm_prot.h>
#include "PongSleepVotes.h"

extern int pong_gpu_ld32(uintptr_t,uint32_t *),pong_gpu_st32(uintptr_t,uint32_t);   // not 0: the bus refused it, and the kernel goes on
extern vm_offset_t ml_io_map(vm_offset_t,vm_size_t),ml_io_map_with_prot(vm_offset_t,vm_size_t,vm_prot_t);
extern int pong_memvote_held(const uint32_t *address,uint32_t *value,unsigned count,bool alone);   // PongMemVote.c
int pong_sleep_votes_write(unsigned may);
void pong_sleep_votes_drop(void);
bool pong_sleep_votes_wanted(void);

static LCK_GRP_DECLARE(votes_group,"pong sleep votes");
static LCK_MTX_DECLARE(votes_lock,&votes_group);
enum {Block=0x17a20000,BlockSize=0x4000,Names=0x80860000,NamesSize=0x20000};
static vm_offset_t block;
static uint32_t address[PongVoteNames];
static struct pong_votes table;
static unsigned parts;
static int last;
static bool refused;

bool pong_sleep_votes_wanted(void) {return parts!=0;}
uint32_t pong_set_load(uint32_t at)
{
    uint32_t v=~0u;
    if (pong_gpu_ld32(block+at,&v)) refused=true;
    return v;
}
void pong_set_store(uint32_t at,uint32_t value) {if (pong_gpu_st32(block+at,value)) refused=true;}

/* The addresses, from the table that the boot firmware leaves in memory (Linux: cmd-db.c). */
static int look_up(void)
{
    if (block) return 0;
    const vm_offset_t db=ml_io_map_with_prot(Names,NamesSize,VM_PROT_READ);
    uint32_t *copy=db?kalloc_data(NamesSize,Z_WAITOK):NULL;
    int error=copy?0:ENOMEM;
    for (unsigned i=0;i<NamesSize/4 && !error;i++) if (pong_gpu_ld32(db+4*i,&copy[i])) error=EIO;
    const uint8_t *b=(const uint8_t *)copy;
    if (!error && copy[1]!=0x0c0330db) error=ENXIO;
    for (unsigned n=0;n<PongVoteNames && !error;n++) {
        char name[8];
        strncpy(name,pong_vote_names[n].name,sizeof name);
        address[n]=0;
        for (unsigned s=0;s<8 && copy[2+4*s]&0xffff;s++) {   // slave, header, data; count, version
            const unsigned slave=copy[2+4*s]&0xffff,rows=copy[3+4*s]>>16;
            size_t at=144u+(copy[2+4*s]>>16);
            for (unsigned r=0;r<rows && at+24<=NamesSize;r++,at+=24)
                if (!memcmp(b+at,name,8) && *(const uint32_t *)(b+at+16)>>16==slave) address[n]=*(const uint32_t *)(b+at+16);
        }
        if (!address[n] || address[n]&3 || (address[n]>>16!=3 && address[n]>>16!=5)) error=ENXIO;
    }
    if (copy) kfree_data(copy,NamesSize);
    const vm_offset_t map=error?0:ml_io_map(Block,BlockSize);
    uint32_t version=0;
    if (!error && (!map || pong_gpu_ld32(map,&version) || version!=0x20700)) error=ENXIO;
    if (!error) block=map;
    return error;
}

/* The last core. How many were written, negative: none, and why (PongSleepVotes.h); -2 what we hold cannot be read, -3 it is no vote. */
int pong_sleep_votes_write(unsigned may)
{
    uint32_t held[PongVoteNames];
    table.count=0;
    if (!(parts&may) || !block) return last=0;
    if (pong_memvote_held(address,held,PongVoteNames,true)) return last=-2;
    if (!pong_votes_plan(&table,address,held,parts&may)) return last=-3;
    refused=false;
    last=pong_votes_write(&table);
    if (last>=0 && refused) last=-5;
    if (last<0) {pong_votes_off(); table.count=0;}
    return last;
}
void pong_sleep_votes_drop(void)
{
    if (table.count) pong_votes_off();
}

static int votes_parts SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int want=(int)parts,error=sysctl_handle_int(oidp,&want,0,req);
    if (error || !req->newptr) return error;
    if (want<0 || want>=PongVotesParts) return EINVAL;
    lck_mtx_lock(&votes_lock);
    if (want) error=look_up();
    if (!error) parts=(unsigned)want;
    lck_mtx_unlock(&votes_lock);
    return error;
}
SYSCTL_PROC(_kern,OID_AUTO,pong_sleep_votes,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,0,votes_parts,"I",
    "Given up in a deep sleep: 1 the buses and the memory 2 the rails 4 those of the display");

static int votes_list SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp,arg1,arg2)
    enum {Text=2000};
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    if (req->newptr) return EPERM;
    if (!req->oldptr) return SYSCTL_OUT(req,NULL,Text);
    char *text=kalloc_data(Text,Z_WAITOK|Z_ZERO);
    if (!text) return ENOMEM;
    uint32_t held[PongVoteNames]={0};
    lck_mtx_lock(&votes_lock);
    int error=look_up();
    if (!error) error=pong_memvote_held(address,held,PongVoteNames,false);
    int used=scnprintf(text,Text,"parts %u, last sleep %d%s",parts,last,error?", the votes cannot be read":"");
    for (unsigned n=0;n<PongVoteNames && !error;n++) {
        used+=scnprintf(text+used,(size_t)(Text-used),"\n%-8s %x %x",pong_vote_names[n].name,address[n],held[n]);
        for (unsigned i=0;i<table.count;i++)
            if (table.v[i].address==address[n]) used+=scnprintf(text+used,(size_t)(Text-used)," asleep %x awake %x",table.v[i].sleep,table.v[i].wake);
    }
    lck_mtx_unlock(&votes_lock);
    error=SYSCTL_OUT(req,text,(size_t)used+1);
    kfree_data(text,Text);
    return error;
}
SYSCTL_PROC(_kern,OID_AUTO,pong_sleep_votes_list,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_MASKED,NULL,0,votes_list,"A","The power controller's votes of this processor (read only)");
