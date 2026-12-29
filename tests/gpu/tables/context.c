/* The GPU's SMMU context without an upper region: what a walk of the upper half finds once the CP cleared EPD1. */
#include "ArmSmmu4K/ArmSmmu4KContext.h"
#include <assert.h>
#include <stdio.h>
int main(void)
{
    const uint64_t root=0x980001000, empty=0x980002000, address=0x0000fffffffff000;
    ArmSmmu4KConfig lower={.table_physical=root,.input_bits=48,.output_bits=36};
    ArmSmmu4KResult tables={.root_physical=root,.mair=0xff44,.table_pages=1,.start_level=0};
    ArmSmmu4KContextConfig c={.lower=&lower,.lower_tables=&tables,.id0=1u<<30,.id2=(1u<<12)|(5u<<8)|(5u<<4),.asid=7,.coherent_walk=1,.continue_after_fault=1};
    ArmSmmu4KContextImage v,seen;
    assert(!ArmSmmu4KEncodeContext(&c,&v) && v.tcr>>23&1 && !(v.ttbr1&address) && !(v.tcr>>16&63));
    c.empty_upper=empty;
    assert(!ArmSmmu4KEncodeContext(&c,&v));
    /* EPD1 stays set for a CP that leaves it alone; with it cleared, the walk is the lower one's in size and attributes, and starts in the empty page. */
    assert(v.tcr>>23&1 && (v.tcr>>16&0x3f7f)==(v.tcr&0x3f7f) && (v.ttbr1&address)==empty && v.ttbr1>>48==7 && (v.ttbr0&address)==root);
    c.ttbr0_switched=1;
    seen=v; seen.tcr&=~(1u<<23); seen.ttbr0=0x0010000980009000; assert(!ArmSmmu4KValidateContextReadback(&c,&seen));
    seen.ttbr1=(uint64_t)16<<48|empty; assert(!ArmSmmu4KValidateContextReadback(&c,&seen));            /* another ASID */
    seen.ttbr1=(uint64_t)16<<48; assert(ArmSmmu4KValidateContextReadback(&c,&seen)==ArmSmmu4KStateMismatch);   /* the empty page is gone */
    c.empty_upper=empty+8; assert(ArmSmmu4KEncodeContext(&c,&v)==ArmSmmu4KArgument);
    c.empty_upper=1ull<<36; assert(ArmSmmu4KEncodeContext(&c,&v)==ArmSmmu4KArgument);
    c.empty_upper=root; assert(ArmSmmu4KEncodeContext(&c,&v)==ArmSmmu4KArgument);
    puts("ok: the upper half ends in a page of zeros"); return 0;
}
