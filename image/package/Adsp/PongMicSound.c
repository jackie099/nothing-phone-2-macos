// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "PongMicSound.h"
#include <string.h>

// ---- Levels, in whole numbers: a kernel does not use floating point ----
// A quarter of a sine in 120 steps, so 480 steps are one turn and 100 Hz moves one step per frame.
static const int16_t quarter[121]={0,429,858,1286,1715,2143,2571,2998,3425,3851,4277,4702,5126,5549,5971,6393,6813,7232,7649,8066,8481,8894,9306,9717,10126,10533,10938,11341,11743,12142,12539,12935,13328,13718,14107,14492,14876,15257,15635,16011,16383,16754,17121,17485,17846,18204,18559,18911,19260,19605,19947,20286,20621,20952,21280,21605,21925,22242,22555,22864,23170,23471,23768,24062,24351,24636,24916,25193,25465,25732,25996,26255,26509,26759,27004,27245,27481,27712,27938,28160,28377,28589,28796,28998,29196,29388,29575,29757,29934,30106,30273,30434,30591,30742,30888,31028,31163,31293,31418,31537,31650,31759,31862,31959,32051,32137,32218,32294,32364,32428,32487,32540,32587,32630,32666,32697,32722,32742,32756,32764,32767};
static int sine(unsigned step)
{
    step%=480;
    const unsigned n=step%240,v=n>120 ? 240-n : n;
    return step>=240 ? -quarter[v] : quarter[v];
}
static const uint8_t steps[MicTones]={10,9,11};         // 1000, 900 and 1100 Hz
static void measure(struct mic_levels *l,const int16_t *p,unsigned frames)
{
    for (unsigned i=0;i<frames;i++) {
        const int v=p[i];
        const uint32_t size=(uint32_t)(v<0 ? -v : v);
        l->energy+=(uint64_t)size*size;
        l->nonzero+=size!=0;
        if (size>l->peak) l->peak=size;
        for (unsigned t=0;t<MicTones;t++) {
            const unsigned at=l->fill*steps[t];
            l->sine[t]+=v*sine(at);
            l->cosine[t]+=v*sine(at+120);
        }
        if (++l->fill<MIC_BLOCK) continue;
        // At most 2^28 each after the shift, so 100 blocks fit.
        for (unsigned t=0;t<MicTones;t++) {
            const int64_t a=l->sine[t]>>15,b=l->cosine[t]>>15;
            l->power[t]+=(uint64_t)(a*a+b*b);
            l->sine[t]=l->cosine[t]=0;
        }
        l->fill=0;
        l->blocks++;
    }
    l->frames+=frames;
}
// 16 bits of fraction, by squaring
static int64_t log2_16(uint64_t x)
{
    if (!x) x=1;
    const unsigned top=63-(unsigned)__builtin_clzll(x);
    uint64_t m=top>=31 ? x>>(top-31) : x<<(31-top);
    int64_t r=(int64_t)top<<16;
    for (unsigned bit=1u<<15;bit;bit>>=1) {
        m=(m*m)>>31;
        if (m>>32) {m>>=1;r+=bit;}
    }
    return r;
}
static int tenths(uint64_t a,uint64_t b) {return a ? (int)(((log2_16(a)-log2_16(b))*30103/1000+32768)>>16) : -1500;}
struct mic_numbers mic_numbers(const struct mic_levels *l)
{
    struct mic_numbers n={.peak=-1500,.rms=-1500,.tone={-1500,-1500,-1500}};
    const uint64_t half=32768ull*MIC_BLOCK/2;           // what a sine of full scale adds up to
    if (l->frames) {
        n.peak=tenths((uint64_t)l->peak*l->peak,1ull<<30);
        n.rms=tenths(l->energy,l->frames<<30);
    }
    if (l->blocks) for (unsigned t=0;t<MicTones;t++) n.tone[t]=tenths(l->power[t],l->blocks*half*half);
    return n;
}

// ---- Time: where a period belongs on the client's scale ----
#define RING(n) ((uint64_t)(n)&(PongMicFrames-1))
static int64_t frames_at(uint64_t ns) {return (int64_t)(ns/125000*6+ns%125000*6/125000);}  // 48 frames per ms

void mic_sound_begin(struct mic_sound *s)
{
    s->total=s->low=s->anchor=0;
    s->window=0;
    s->placed=false;
    memset(&s->levels,0,sizeof s->levels);
}
void mic_sound_start(struct mic_sound *s,uint64_t origin)
{
    MIC_SET(s->listen,0);
    MIC_SET(s->origin,origin);
    unsigned next=s->seed+1;
    if (!next) next=1;
    MIC_SET(s->seed,next);
    MIC_SET(s->listen,1);
}
void mic_sound_stop(struct mic_sound *s) {MIC_SET(s->listen,0);}

static void record(struct mic_sound *s,const int16_t *p,unsigned frames)
{
    PongMicPCM *r=s->ring;
    const unsigned seed=MIC_GET(s->seed);
    if (!r) return;
    if (seed!=s->seen) {
        const uint64_t origin=MIC_GET(s->origin);
        if (MIC_GET(s->seed)!=seed) return;             // yet another start, the next period sees it
        MIC_SET(r->seed,0);
        s->zero=frames_at(origin);
        MIC_SET(r->head,0);
        s->seen=seed;
        s->fade=0;
    }
    s->placed=true;
    int64_t at=s->total+s->anchor-frames-s->zero;       // of the first frame
    int64_t head=(int64_t)r->head;
    unsigned i=0;
    if (at+(int64_t)frames<=head) return;               // before the start, or already covered
    if (at<head) {i=(unsigned)(head-at);at=head;}
    if (at>head) {
        // Silence for the time that has no sound.
        if (head) s->gaps++;
        int64_t from=at-head>PongMicFrames ? at-PongMicFrames : head;
        for (;from<at;from++) r->mono[RING(from)]=0;
        s->fade=0;
    }
    for (;i<frames;i++,at++) {
        int v=p[i];
        if (s->fade<MIC_FRAMES) v=v*(int)s->fade++/(int)MIC_FRAMES;
        r->mono[RING(at)]=(int16_t)v;
    }
    MIC_SET(r->head,(uint64_t)at);
    MIC_SET(r->seed,seed);
}
// Periods follow each other without a gap. Their common place comes from the least delayed one: the link's thread sees them a few ms
// late, one more, one less. Once in use it only moves when the best of a second is 10 ms late (sound was lost) or 2 ms early.
static void place(struct mic_sound *s,unsigned frames,uint64_t now)
{
    s->total+=frames;
    const int64_t lag=frames_at(now)-s->total;
    if (!s->window || lag<s->low) s->low=lag;
    s->window++;
    if (!s->placed) s->anchor=s->low;
    else if (s->window>=100) {
        if (s->low>s->anchor+(int64_t)MIC_FRAMES || s->low<s->anchor-(int64_t)MIC_FRAMES/5) {s->anchor=s->low;s->jumps++;}
        s->window=0;
    }
}
void mic_sound_put(struct mic_sound *s,const int16_t *p,unsigned frames,uint64_t now)
{
    place(s,frames,now);
    switch (MIC_GET(s->mode)) {
    case MicMeasure:measure(&s->levels,p,frames);break;
    case MicRecord:if (MIC_GET(s->listen)) record(s,p,frames);break;
    }
}
