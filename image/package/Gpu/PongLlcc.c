/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * The system cache in front of the DRAM (kern.pong_llcc). The firmware leaves it off for the CPU and the GPU, so every miss
 * in the CPU's own caches goes to the DRAM. Linux programs and activates these slices when it starts; so does this, on request:
 * 0 all off, 1 the CPU's, 2 the CPU's and the GPU's (its requests are then marked by PongAdrenoCp.cpp).
 * The cache sits at the memory, behind every processor and device, so switching it changes what is fast, not what is seen. */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include <sys/kauth.h>
#include <sys/errno.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <mach/vm_prot.h>
#include <pexpert/pexpert.h>
#include "PongLlccTable.h"
extern vm_offset_t ml_io_map(vm_offset_t,vm_size_t);
extern vm_offset_t ml_io_map_with_prot(vm_offset_t,vm_size_t,vm_prot_t);
extern void IODelay(unsigned microseconds);
extern void IOLog(const char *format,...);
extern int pong_gpu_ld32(uintptr_t,uint32_t *);         // Nonzero: the bus refused it, and the kernel goes on
extern int pong_gpu_st32(uintptr_t,uint32_t);
extern int pong_gpu_slc_route(unsigned slice);          // PongAdrenoCp.cpp. 0: done

static LCK_GRP_DECLARE(llcc_group,"pong llcc");
static LCK_MTX_DECLARE(llcc_lock,&llcc_group);
static struct {
    vm_offset_t all,bank;
    uint32_t version,banks,at;                          // at: the register of the first refused access
    int mode;                                           // -1: as the firmware left it
    bool refused;
    const char *error;
} llcc={.mode=-1,.error="none"};

static uint32_t llcc_read(uint32_t at) {
    uint32_t v=0;
    if(llcc.refused || !pong_llcc_ours(at,false) || pong_gpu_ld32(llcc.all+at,&v)) {
        if(!llcc.refused)llcc.at=at;
        llcc.refused=true;
        return 0;
    }
    return v;
}
static void llcc_write(uint32_t at,uint32_t v) {
    if(llcc.refused || !pong_llcc_ours(at,true) || pong_gpu_st32(llcc.all+at,v)) {
        if(!llcc.refused)llcc.at=at;
        llcc.refused=true;
    }
}
static void llcc_bit(uint32_t at,unsigned id,bool on) {
    const uint32_t v=llcc_read(at);
    llcc_write(at,(v&~(1u<<id)) | (uint32_t)on<<id);
}
static const char *llcc_look(void) {
    if(llcc.refused)return "the bus refused an access";
    if(llcc.version)return NULL;
    if(!llcc.bank && !(llcc.bank=ml_io_map_with_prot(PongLlccBank0+(PongLlccBanks&~0x3fff),0x4000,VM_PROT_READ)))return "map";
    if(!llcc.all && !(llcc.all=ml_io_map(PongLlccAll,PongLlccWindow)))return "map";
    uint32_t v=0;
    if(pong_gpu_ld32(llcc.bank+(PongLlccBanks&0x3fff),&v)) {llcc.refused=true;llcc.at=PongLlccBanks;return "the bus refused an access";}
    llcc.banks=v>>28;
    v=llcc_read(PongLlccVersion);
    if(llcc.refused)return "the bus refused an access";
    if(llcc.banks!=4)return "not four banks";
    if(v<PongLlccV21 || v>=PongLlccV41)return "not version 2.1";
    llcc.version=v;
    return NULL;
}
static const char *llcc_act(unsigned id,bool on) {
    const uint32_t v=(on?1u:2u)<<1;                     // The request, then the same without the trigger bit
    llcc_write(pong_llcc_act(id),v|1);
    llcc_write(pong_llcc_act(id),v);
    for(unsigned us=0;!llcc.refused;us++) {
        if(!(llcc_read(pong_llcc_status(id))&(on?PongLlccInactive:PongLlccActive)))break;
        if(us>=200)return on?"a slice does not start":"a slice does not stop";
        IODelay(1);
    }
    return llcc.refused?"the bus refused an access":NULL;
}
static const char *llcc_slice_on(const struct pong_llcc_slice *s) {
    const uint32_t w0=pong_llcc_word0(s),w1=pong_llcc_word1(s,llcc.banks);
    llcc_write(pong_llcc_attr1(s->id),w1);
    llcc_write(pong_llcc_attr0(s->id),w0);
    llcc_bit(PongLlccDisCap,s->id,false);
    llcc_bit(PongLlccRetain,s->id,s->retain);
    llcc_bit(PongLlccWrEn,s->id,s->write_en);
    llcc_bit(PongLlccWrCache,s->id,false);
    if(!llcc.refused && (llcc_read(pong_llcc_attr0(s->id))!=w0 || llcc_read(pong_llcc_attr1(s->id))!=w1))return "a slice does not read back";
    return llcc_act(s->id,true);
}
static const char *llcc_set(int mode) {
    const char *why=llcc_look();
    if(!why && mode<2 && llcc.mode==2 && pong_gpu_slc_route(0))why="the GPU does not take the route";    // Before its slices stop
    for(unsigned i=0;!why && i<PongLlccSlices;i++) {
        const struct pong_llcc_slice *s=&pong_llcc_slice[i];
        const int need=s->group==PongLlccCpu?1:2;
        const bool on=mode>=need,was=llcc.mode>=need;
        if(on!=was)why=on?llcc_slice_on(s):llcc_act(s->id,false);
    }
    if(!why && mode==2 && llcc.mode!=2 && pong_gpu_slc_route(PongLlccGpuSlice))why="the GPU does not take the route";
    if(!why)llcc.mode=mode;
    return why;
}
/* Once at boot, before the GPU starts: as Linux does when its driver loads. pong-slc=N picks another setting, -1 none. */
void pong_llcc_start(void);
void pong_llcc_start(void) {
    int mode=PongLlccAtBoot;
    PE_parse_boot_argn("pong-slc",&mode,sizeof mode);
    if(mode<0 || mode>2)return;
    lck_mtx_lock(&llcc_lock);
    const char *why=llcc_set(mode);
    if(why)llcc.error=why;
    lck_mtx_unlock(&llcc_lock);
    IOLog("pong-llcc: %d, %s\n",llcc.mode,why?why:"on");
}
static int sysctl_pong_llcc SYSCTL_HANDLER_ARGS {
#pragma unused(arg1,arg2)
    if(!kauth_cred_issuser(kauth_cred_get()))return EPERM;
    int mode=llcc.mode,rc=sysctl_handle_int(oidp,&mode,0,req);
    if(rc || !req->newptr)return rc;
    if(mode<0 || mode>2)return EINVAL;
    lck_mtx_lock(&llcc_lock);
    const char *why=llcc_set(mode);
    if(why) {llcc.error=why;rc=EIO;}
    lck_mtx_unlock(&llcc_lock);
    return rc;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_llcc, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_llcc, "I", "System cache: -1 as the firmware left it, 0 off, 1 for the CPU, 2 for the CPU and the GPU");

static int sysctl_pong_llcc_stats SYSCTL_HANDLER_ARGS {
#pragma unused(oidp,arg1,arg2)
    enum { size=2048 };
    if(!kauth_cred_issuser(kauth_cred_get()))return EPERM;
    if(req->newptr)return EPERM;
    if(!req->oldptr)return SYSCTL_OUT(req,NULL,size);
    char *text=kalloc_data(size,Z_WAITOK|Z_ZERO);
    if(!text)return ENOMEM;
    lck_mtx_lock(&llcc_lock);
    const char *look=llcc_look();
    size_t used=scnprintf(text,size,"mode=%d error=\"%s\" look=\"%s\" version=%x banks=%u refused=%d at=%x\n",llcc.mode,llcc.error,look?look:"ok",
        llcc.version,llcc.banks,llcc.refused,llcc.at);
    if(!look) {
        used+=scnprintf(text+used,size-used,"no cap alloc=%08x retain=%08x",llcc_read(PongLlccDisCap),llcc_read(PongLlccRetain));
        used+=scnprintf(text+used,size-used," write id=%08x write cacheable=%08x\n",llcc_read(PongLlccWrEn),llcc_read(PongLlccWrCache));
        for(unsigned i=0;i<PongLlccSlices;i++) {
            const struct pong_llcc_slice *s=&pong_llcc_slice[i];
            used+=scnprintf(text+used,size-used,"%2u %-12s status=%08x",s->id,s->name,llcc_read(pong_llcc_status(s->id)));
            used+=scnprintf(text+used,size-used," ways=%08x size=%08x want %08x %08x\n",llcc_read(pong_llcc_attr0(s->id)),llcc_read(pong_llcc_attr1(s->id)),
                pong_llcc_word0(s),pong_llcc_word1(s,llcc.banks));
        }
    }
    lck_mtx_unlock(&llcc_lock);
    const int rc=SYSCTL_OUT(req,text,used+1);
    kfree_data(text,size);
    return rc;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_llcc_stats, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_llcc_stats, "A", "System cache: version, and each slice as the hardware has it; reads only");
