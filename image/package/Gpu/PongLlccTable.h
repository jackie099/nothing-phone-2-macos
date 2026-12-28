/* SPDX-License-Identifier: GPL-2.0-only
 * The system cache in front of the DRAM (LLCC v2.1, 4 MB): which parts of it we use, and the register words for them.
 * Numbers: the slice table of this chip in the phone's stock kernel (cape_data) and in Linux (sm8450_data), which agree for
 * every slice named here. No hardware access; tests/power checks them on the Mac. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
enum {
    PongLlccBank0=0x19200000,PongLlccAll=0x19a00000,            // One bank; all banks at once (writes go to each)
    PongLlccWindow=0x38000,
    PongLlccDisCap=0x21f00,PongLlccRetain=0x21f04,PongLlccWrEn=0x21f20,PongLlccWrCache=0x21f2c,
    PongLlccVersion=0x34000,PongLlccBanks=0x3400c,              // The second one is read from bank 0, as Linux does
    PongLlccV21=0x02010000,PongLlccV41=0x04010000,
    PongLlccGpuSlice=12,PongLlccAtBoot=1,
    PongLlccActive=1,PongLlccInactive=2,                        // Status: that request is still being worked on
};
enum pong_llcc_group { PongLlccCpu=1,PongLlccGpu=2 };
struct pong_llcc_slice { uint8_t id,group,priority;bool fixed,retain,write_en;uint16_t kb,ways;const char *name; };
static const struct pong_llcc_slice pong_llcc_slice[]={
    {1,PongLlccCpu,1,false,true,false,3072,0xffff,"CPU"},
    {13,PongLlccCpu,1,true,false,false,768,0xffff,"MMU walks"},
    {31,PongLlccCpu,1,true,false,false,512,0xffff,"write cache"},
    {23,PongLlccCpu,1,true,false,false,256,0x0fff,"CPU tags"},
    {5,PongLlccCpu,1,true,true,false,512,0xffff,"CPU walks"},
    {11,PongLlccGpu,1,true,true,false,512,0xffff,"GPU walks"},
    {12,PongLlccGpu,1,true,true,true,2048,0xffff,"GPU"},
};
enum { PongLlccSlices=sizeof(pong_llcc_slice)/sizeof(pong_llcc_slice[0]) };
static inline uint32_t pong_llcc_act(unsigned id) {return id*0x1000;}
static inline uint32_t pong_llcc_status(unsigned id) {return id*0x1000+4;}
static inline uint32_t pong_llcc_attr0(unsigned id) {return 0x21000+8*id;}
static inline uint32_t pong_llcc_attr1(unsigned id) {return 0x21004+8*id;}
static inline uint32_t pong_llcc_word0(const struct pong_llcc_slice *s) {return (uint32_t)s->ways<<16;}
static inline uint32_t pong_llcc_word1(const struct pong_llcc_slice *s,unsigned banks) {
    return (uint32_t)s->fixed<<3 | (uint32_t)s->priority<<4 | (uint32_t)(s->kb*1024u/banks/64u)<<16;
}
/* The only registers that may be touched, all of them ones that Linux touches on this phone at every boot. */
static inline bool pong_llcc_ours(uint32_t at,bool write) {
    if(at==PongLlccDisCap || at==PongLlccRetain || at==PongLlccWrEn || at==PongLlccWrCache)return true;
    if(at==PongLlccVersion)return !write;
    for(unsigned i=0;i<PongLlccSlices;i++) {
        const unsigned id=pong_llcc_slice[i].id;
        if(at==pong_llcc_attr0(id) || at==pong_llcc_attr1(id))return true;
        if(at==(write?pong_llcc_act(id):pong_llcc_status(id)))return true;
    }
    return false;
}
