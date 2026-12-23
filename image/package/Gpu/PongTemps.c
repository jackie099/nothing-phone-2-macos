/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * kern.pong_temps: every temperature sensor of the SoC, read when somebody asks: root here, and PongHeat.c.
 * Loads only, through read-only mappings: no thresholds, no interrupts, nothing the firmware set is changed.
 * The sensors sit in the always-on block and need no clock vote. Linux reads the same words from EL1 on this phone. */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include <sys/kauth.h>
#include <sys/errno.h>
#include <sys/malloc.h>
#include <kern/kalloc.h>
#include <mach/vm_prot.h>
#include "PongTemps.h"

extern vm_offset_t ml_io_map_with_prot(vm_offset_t,vm_size_t,vm_prot_t);
extern int pong_gpu_ld32(uintptr_t,uint32_t *); // Nonzero: the bus refused the load, and the kernel goes on
extern void pong_temps_read(struct pong_tsens_now now[PongTsensControllers]);

static LCK_GRP_DECLARE(temps_group,"pong temps");
static LCK_MTX_DECLARE(temps_lock,&temps_group);
static vm_offset_t temps_tm[PongTsensControllers],temps_srot[PongTsensControllers]; // Mapped at the first read, then kept

static void temps_load(unsigned c,struct pong_tsens_now *n) {
    const struct pong_tsens *t=&pong_tsens[c];
    *n=(struct pong_tsens_now){0};
    for(unsigned s=0;s<PongTsensSensors;s++)n->state[s]="off";
    if(!temps_srot[c])temps_srot[c]=ml_io_map_with_prot(t->srot,PongTsensControl+4,VM_PROT_READ);
    if(!temps_tm[c])temps_tm[c]=ml_io_map_with_prot(t->tm,PongTsensStatus+4*PongTsensSensors,VM_PROT_READ);
    n->answers=temps_srot[c] && temps_tm[c] && !pong_gpu_ld32(temps_srot[c]+PongTsensVersion,&n->version) &&
        !pong_gpu_ld32(temps_srot[c]+PongTsensControl,&n->control);
    if(!n->answers || n->version>>28!=2)return; // Or another register layout
    for(unsigned s=0;s<PongTsensSensors;s++) {
        uint32_t word[PongTsensReads]={0};
        unsigned got=0;
        if(!pong_tsens_enabled(n->control,s))continue;
        while(got<PongTsensReads && !pong_gpu_ld32(temps_tm[c]+PongTsensStatus+4*s,&word[got]))
            if(word[got++]&PongTsensValid)break;
        n->state[s]=got?pong_tsens_pick(word,got,&n->tenths[s]):"refused";
        if(got && strcmp(n->state[s],"none"))n->valid|=1u<<s;
    }
}
void pong_temps_read(struct pong_tsens_now now[PongTsensControllers]) {
    lck_mtx_lock(&temps_lock);
    for(unsigned c=0;c<PongTsensControllers;c++)temps_load(c,&now[c]);
    lck_mtx_unlock(&temps_lock);
}
static size_t temps_report(char *text,size_t size) {
    struct pong_tsens_now now[PongTsensControllers];
    size_t used=0;
    pong_temps_read(now);
    for(unsigned c=0;c<PongTsensControllers;c++) {
        const struct pong_tsens_now *n=&now[c];
        if(!n->answers) {
            used+=scnprintf(text+used,size-used,"tsens%u unreadable\n",c);
            continue;
        }
        used+=scnprintf(text+used,size-used,"tsens%u version=%u.%u.%u control=0x%x\n",c,n->version>>28,n->version>>16&0xfff,n->version&0xffff,n->control);
        for(unsigned s=0;s<PongTsensSensors && n->version>>28==2;s++)
            used+=scnprintf(text+used,size-used,"%s %s %d %s\n",pong_tsens[c].sensor[s].zone,pong_tsens[c].sensor[s].part,n->tenths[s],n->state[s]);
    }
    return used;
}
static int sysctl_pong_temps SYSCTL_HANDLER_ARGS {
#pragma unused(oidp,arg1,arg2)
    enum { size=2048 };
    if(!kauth_cred_issuser(kauth_cred_get()))return EPERM;
    if(req->newptr)return EPERM;
    if(!req->oldptr)return SYSCTL_OUT(req,NULL,size);
    char *text=kalloc_data(size,Z_WAITOK|Z_ZERO);
    if(!text)return ENOMEM;
    const size_t used=temps_report(text,size);
    const int rc=SYSCTL_OUT(req,text,used+1);
    kfree_data(text,size);
    return rc;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_temps, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_temps, "A", "SoC temperatures: zone, part, 0.1 C, valid/stable/none/off/refused");
