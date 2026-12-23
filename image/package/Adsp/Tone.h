// SPDX-License-Identifier: BSD-2-Clause-Patent
// Entire finite waveform. The DSP can only read these pages. No gain input.
constexpr unsigned Frames=1920, Period=Frames*8, PeriodMs=Frames/48;
constexpr unsigned Lead=12, Tail=4, Window=4, Periods=24;
// Repeat the four read-only zero slots during pre-roll. WRITE_DONE frees
// each slot before its next use. The burst and tail each play just once.
constexpr unsigned MappedLead=Window, MappedPeriods=MappedLead+8+Tail;
constexpr unsigned Bytes=Period*MappedPeriods;
constexpr int Peak=1<<22; // Q31, 1/512 full-scale
constexpr uint64_t Iova=0x90004000, Dsp=Iova|(1ull<<32);
static_assert(Periods==Lead+8+Tail && Lead>=Window && PeriodMs==40);
static_assert(Bytes==245760 && Bytes%16384==0);
static constexpr uint64_t pcmAddress(unsigned slot){
    unsigned index=slot<Lead ? slot%MappedLead : MappedLead+(slot-Lead);
    return Dsp+index*Period;
}
static_assert(pcmAddress(Periods-1)+Period==Dsp+Bytes);
static void waveform(int32_t *pcm,bool silence,unsigned start,unsigned count) {
    // One quadrant sampled at 48 kHz, integer 1 kHz sine.
    constexpr int q[]={0,4277,8481,12539,16384,19947,23170,25997,28378,30274,31650,32488,32768};
    for (unsigned j=0;j<count;++j) {
        unsigned i=start+j;
        int v=0;
        if (!silence && i>=Frames*MappedLead && i<Frames*(MappedPeriods-Tail)) {
            unsigned phase=i%24;
            unsigned gain=i-Frames*MappedLead, remaining=Frames*(MappedPeriods-Tail)-1-i;
            if (remaining<gain) gain=remaining;
            if (gain>960) gain=960; // 20 ms envelope
            v=int((int64_t(q[phase>12?24-phase:phase])*128*gain)/960);
            if (i%48>=24) v=-v;
        }
        pcm[2*j]=0;
        pcm[2*j+1]=v>Peak?Peak:v< -Peak?-Peak:v;
    }
}
// A 36-bit stage 1 walk with two guard holes, identical granules to Wi-Fi.
// 0xfc3 = normal NC, Inner shareable, AF, nG, AP=11 (read-only). XN.
static uint64_t descriptor(unsigned i,uint64_t base,const uint64_t *pa) {
    if (i==(Iova>>30)) return (base+4096)|3;
    if (i==512+((Iova>>21)&511)) return (base+8192)|3;
    unsigned leaf=i-1024-((Iova>>12)&511);
    if (leaf>=Bytes/4096) return 0;
    return (pa[leaf/4]+4096*(leaf%4))|(3ull<<53)|0xfc3;
}
