// SPDX-License-Identifier: BSD-2-Clause-Patent
// PongMicSound.c against floating point, and its ring against clocks that drift, jitter, lose sound and jump.
#include "PongMicSound.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(x) do {if (!(x)) {printf("FAILED line %d: %s\n",__LINE__,#x);return 1;}} while (0)
static double db(double x) {return x>0 ? 20*log10(x) : -150;}
static uint64_t seed=1;
static double noise(void) {seed=seed*6364136223846793005ull+1442695040888963407ull;return (double)(int32_t)(seed>>32)/2147483648.0;}

static int levels(void)
{
    static const double hz[]={1000,900,1100,950,440,3000};
    static const double size[]={1,0.5,0.1,0.01,0.001,0.0002};
    for (unsigned h=0;h<6;h++) for (unsigned a=0;a<6;a++) {
        struct mic_sound s={.mode=MicMeasure};
        double energy=0,peak=0,re[3]={0},im[3]={0},power[3]={0};
        mic_sound_begin(&s);
        for (unsigned n=0;n<96000;) {
            int16_t p[MIC_FRAMES];
            for (unsigned i=0;i<MIC_FRAMES;i++,n++) {
                double v=size[a]*sin(2*M_PI*hz[h]*n/48000+0.7)*32767+noise()*3;
                p[i]=(int16_t)fmax(-32768,fmin(32767,rint(v)));
                energy+=(double)p[i]*p[i];
                peak=fmax(peak,fabs((double)p[i]));
                for (unsigned t=0;t<3;t++) {
                    const double f=t==0 ? 1000 : t==1 ? 900 : 1100;
                    re[t]+=p[i]*sin(2*M_PI*f*n/48000);
                    im[t]+=p[i]*cos(2*M_PI*f*n/48000);
                }
                if ((n+1)%4800==0) for (unsigned t=0;t<3;t++) {power[t]+=re[t]*re[t]+im[t]*im[t];re[t]=im[t]=0;}
            }
            mic_sound_put(&s,p,MIC_FRAMES,n*125000ull/6);
        }
        const struct mic_numbers m=mic_numbers(&s.levels);
        CHECK(s.levels.frames==96000 && s.levels.blocks==20);
        CHECK(fabs(m.peak/10.0-db(peak/32768))<0.12 && fabs(m.rms/10.0-db(sqrt(energy/96000)/32768))<0.12);
        for (unsigned t=0;t<3;t++) {
            const double want=db(sqrt(power[t]/20)/(32768.0*2400));
            // Near silence the whole numbers may differ from the exact ones. Down to -100 dB they agree.
            if (want>-100) CHECK(fabs(m.tone[t]/10.0-want)<(want>-80 ? 0.15 : 1.5));
            else CHECK(m.tone[t]<-950);
        }
    }
    // The loudest possible sound for the longest possible time does not overflow.
    struct mic_sound s={.mode=MicMeasure};
    mic_sound_begin(&s);
    int16_t p[MIC_FRAMES];
    for (unsigned n=0;n<1000;n++) {
        for (unsigned i=0;i<MIC_FRAMES;i++) p[i]=i%48<24 ? 32767 : -32768;
        mic_sound_put(&s,p,MIC_FRAMES,n);
    }
    const struct mic_numbers m=mic_numbers(&s.levels);
    CHECK(m.peak==0 && m.rms<=0 && m.rms>=-1 && abs(m.tone[0]-21)<=1);          // a square wave: 4/pi
    struct mic_sound quiet={.mode=MicMeasure};
    mic_sound_begin(&quiet);
    memset(p,0,sizeof p);
    for (unsigned n=0;n<20;n++) mic_sound_put(&quiet,p,MIC_FRAMES,n);
    CHECK(mic_numbers(&quiet.levels).peak==-1500 && mic_numbers(&quiet.levels).tone[0]==-1500 && !quiet.levels.nonzero);
    return 0;
}

// The sound is a counter of its own time, so that a reader can tell from the ring when it was recorded.
static PongMicPCM ring;
static int timeline(double ppm,double jitter,unsigned lose_at,unsigned lose,unsigned stall_at,double stall_ms)
{
    static struct mic_sound s;
    memset(&s,0,sizeof s);memset(&ring,0,sizeof ring);
    s.ring=&ring;s.mode=MicRecord;
    mic_sound_begin(&s);
    const double base=5e9;
    const uint64_t origin=(uint64_t)(base+3.217e8);
    double release=0,worst=0;
    uint64_t written=0;
    for (unsigned k=0;k<12000;k++) {                    // two minutes
        if (k==32) mic_sound_start(&s,origin);
        const double end=base+(k+1)*1e7*(1+ppm*1e-6);  // true time when the period is complete
        double now=end+2e5+fabs(noise())*jitter*1e6;
        if (k==stall_at) release=end+stall_ms*1e6;
        if (now<release) now=release;                   // the worker was busy, then everything comes at once
        if (k>=lose_at && k<lose_at+lose) continue;
        int16_t p[MIC_FRAMES];
        for (unsigned i=0;i<MIC_FRAMES;i++) p[i]=(int16_t)(((k*MIC_FRAMES+i)/16)%16000+1000);
        mic_sound_put(&s,p,MIC_FRAMES,(uint64_t)now);
        if (k<34) continue;
        CHECK(ring.seed==s.seed && ring.head>=written && ring.head<=written+MIC_FRAMES+48000);
        written=ring.head;
        // Compare the newest frame's place with the true time of its sound.
        const int v=ring.mono[(ring.head-1)&(PongMicFrames-1)];
        if (v>=1000 && s.fade>=MIC_FRAMES) {
            const double at=base+(((double)k+1)*MIC_FRAMES-1)/48000*1e9*(1+ppm*1e-6);
            const double place=(double)origin+(double)(ring.head-1)/48000*1e9;
            const double off=(place-at)/1e6;
            const bool settling=(k>=lose_at && k<lose_at+lose+220) || k<240;
            CHECK(settling || (off>-12 && off<13));      // after a loss it takes up to 2 s to be sure
            CHECK((double)ring.head/48000*1e9+(double)origin<=now+(fabs(ppm)>100 ? 3e6 : 2.4e6));       // never from the future
            if (!settling && fabs(off)>worst) worst=fabs(off);
        }
    }
    printf("  %+5.0f ppm, jitter %4.1f ms, %2u lost, stall %3.0f ms: place within %4.1f ms, moved %u times, %u gaps\n",ppm,jitter,lose,stall_ms,worst,s.jumps,s.gaps);
    if (!lose && fabs(ppm)<1) CHECK(s.jumps==0 && s.gaps==0);
    CHECK(s.jumps<=2+fabs(ppm)*120/2000+(lose!=0));
    return 0;
}
int main(void)
{
    if (levels()) return 1;
    puts("levels agree with floating point");
    static const double ppm[]={0,40,-40,300,-300};
    for (unsigned i=0;i<5;i++) if (timeline(ppm[i],2.5,~0u,0,~0u,0) || timeline(ppm[i],9,~0u,0,3000,140) || timeline(ppm[i],2.5,5000,30,~0u,0)) return 1;
    return 0;
}
