/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * The SM8475 temperature sensors (Qualcomm TSENS v2), reading and naming only.
 * Bases and zones: stock-cape.dts and Linux 7.3 sm8450.dtsi agree. Registers and the read rule: Linux tsens-v2.c, tsens.c.
 * No kernel calls here, so that tests/host.c can run it on the Mac. */
#ifndef PONG_TEMPS_H
#define PONG_TEMPS_H
#include <stdbool.h>
#include <stdint.h>

enum {
    PongTsensControllers=2,PongTsensSensors=16,PongTsensReads=3,
    PongTsensVersion=0x0, // SROT: major 31:28, minor 27:16, step 15:0
    PongTsensControl=0x4, // SROT: bit 0 running, bits 18:3 one bit per sensor
    PongTsensStatus=0xa0, // TM: one word per sensor
    PongTsensValid=1u<<21,// The result bits 11:0 are signed, in 0.1 C
};
struct pong_tsens {
    uint32_t tm,srot;
    struct { const char *zone,*part; } sensor[PongTsensSensors]; // Stock name, and what Linux says it sits on
};
static const struct pong_tsens pong_tsens[PongTsensControllers]={
    {0x0c263000,0x0c222000,{
        {"aoss-0","soc"},{"cpuss-0","cpuss"},{"cpuss-1","cpuss"},{"cpuss-2","cpuss"},{"cpuss-3","cpuss"},
        {"cpu-1-0","cpu4"},{"cpu-1-1","cpu4"},{"cpu-1-2","cpu5"},{"cpu-1-3","cpu5"},{"cpu-1-4","cpu6"},{"cpu-1-5","cpu6"},
        {"cpu-1-6","cpu7"},{"cpu-1-7","cpu7"},{"cpu-1-8","cpu7"},{"gpuss-0","gpu"},{"gpuss-1","gpu"}}},
    {0x0c265000,0x0c223000,{
        {"aoss-1","soc"},{"cpu-0-0","cpu0"},{"cpu-0-1","cpu1"},{"cpu-0-2","cpu2"},{"cpu-0-3","cpu3"},
        {"nspss-0","cdsp"},{"nspss-1","cdsp"},{"nspss-2","cdsp"},{"video","video"},{"ddr","ddr"},
        {"mdmss-0","modem"},{"mdmss-1","modem"},{"mdmss-2","modem"},{"mdmss-3","modem"},{"camera-0","camera"},{"camera-1","camera"}}},
};

static inline int pong_tsens_tenths(uint32_t word) {
    int value=(int)(word&0xfff);
    return value&0x800?value-0x1000:value;
}
static inline bool pong_tsens_enabled(uint32_t control,unsigned sensor) {
    return (control&1) && (control>>(3+sensor)&1);
}
/* The hardware may be writing the word. Linux takes a valid word at once, else one that two reads in a row agree on.
 * "valid": the hardware says so. "stable": two equal reads without the valid bit. "none": no temperature. */
static inline const char *pong_tsens_pick(const uint32_t *word,unsigned reads,int *tenths) {
    *tenths=0;
    for(unsigned i=0;i<reads;i++)if(word[i]&PongTsensValid) {*tenths=pong_tsens_tenths(word[i]);return "valid";}
    for(unsigned i=1;i<reads;i++)if((word[i]&0xfff)==(word[i-1]&0xfff)) {*tenths=pong_tsens_tenths(word[i]);return "stable";}
    return "none";
}

/* One controller at one moment. PongTemps.c fills it, for its own report and for PongHeat.c. */
struct pong_tsens_now {
    bool answers;                           // The version and control words could be read
    uint32_t version,control;
    uint32_t valid;                         // One bit per sensor with a temperature
    int tenths[PongTsensSensors];           // 0 without one
    const char *state[PongTsensSensors];
};
#endif
