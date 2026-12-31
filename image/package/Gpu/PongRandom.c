// SPDX-License-Identifier: BSD-2-Clause-Patent
// Random numbers of the phone's own generator, mixed into the kernel's. On Apple's machines the boot loader hands over a new seed at every start and the
// security processor adds to it every half an hour (prngseedd). Here the seed was made once, when the image was built (devicetree.py), and there is no such
// processor, so prngseedd ends without having done anything and launchd starts it again every ten seconds. This does both jobs: before the first
// interrupt and every half an hour. Mixing in can only add: the seed of the image and the times of the interrupts stay part of it.
// Two words of the block are all that anybody but its owner reads: Linux' qcom-rng.c ("qcom,sm8450-trng") and the stock device tree
// (qcom,no-qrng-config, no clocks). The numbers themselves are never shown.
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include <sys/random.h>
#include <sys/errno.h>
#include <kern/clock.h>
#include <kern/startup.h>
#include <kern/thread_call.h>
#include <mach/mach_time.h>
#include <mach/vm_types.h>
#include <string.h>
extern vm_offset_t ml_io_map(vm_offset_t,vm_size_t);
extern void IODelay(unsigned microseconds);
extern int pong_gpu_ld32(uintptr_t,uint32_t *);         // Nonzero: the bus refused it, and the kernel goes on

enum {BlockPage=0x010c0000,PageBytes=0x4000,Number=0x3000,Status=0x3004,Ready=1,Words=16,WaitUs=10000,EverySeconds=1800};
static struct {vm_offset_t block; thread_call_t call; uint64_t at; unsigned times,failures; const char *error;} rnd;

// 64 bytes or nothing. A generator that says the same word twice in a row, all zeros or all ones is taken for broken.
static const char *collect(uint32_t *out)
{
    uint32_t status,last=0;
    if (!rnd.block && !(rnd.block=ml_io_map(BlockPage,PageBytes))) return "no mapping";
    for (unsigned i=0;i<Words;i++) {
        for (unsigned us=0;;us+=20) {
            if (pong_gpu_ld32(rnd.block+Status,&status)) return "the bus refused the status";
            if (status&Ready) break;
            if (us>=WaitUs) return "no number within 10 ms";
            IODelay(20);
        }
        if (pong_gpu_ld32(rnd.block+Number,&out[i])) return "the bus refused the number";
        if (!out[i] || out[i]==~0u || out[i]==last) return "always the same number";
        last=out[i];
    }
    return NULL;
}
static void mix(void)
{
    uint32_t words[Words];
    const char *error=collect(words);
    if (!error) {write_random(words,sizeof words); rnd.times++; rnd.at=mach_absolute_time();}
    else rnd.failures++;
    memset_s(words,sizeof words,0,sizeof words);
    rnd.error=error;
}
static void again(__unused thread_call_param_t a,__unused thread_call_param_t b)
{
    uint64_t when,slack;
    mix();
    clock_interval_to_deadline(EverySeconds,NSEC_PER_SEC,&when);
    clock_interval_to_absolutetime_interval(EverySeconds/10,NSEC_PER_SEC,&slack);
    thread_call_enter_delayed_with_leeway(rnd.call,NULL,when,slack,THREAD_CALL_DELAY_LEEWAY);
}
// The kernel's generator is there since the stage before (SYSCTL), no other program and no driver has run yet.
static void random_start(void)
{
    if ((rnd.call=thread_call_allocate(again,NULL))) again(NULL,NULL);
    else mix();
}
STARTUP(EARLY_BOOT,STARTUP_RANK_LAST,random_start);

static int random_status SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp,arg1,arg2)
    char text[160];
    uint64_t ns=0;
    if (req->newptr) return EPERM;
    if (rnd.times) absolutetime_to_nanoseconds(mach_absolute_time()-rnd.at,&ns);
    const int n=scnprintf(text,sizeof text,"times mixed in: %u, last %llu s ago; failures: %u, last answer: %s\n",rnd.times,ns/NSEC_PER_SEC,rnd.failures,
        rnd.error ? rnd.error : "good");
    return SYSCTL_OUT(req,text,(size_t)n+1);
}
SYSCTL_PROC(_kern,OID_AUTO,pong_random,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED,NULL,0,random_status,"A","Numbers of the phone's random generator mixed into the kernel's");
