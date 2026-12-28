// SPDX-License-Identifier: BSD-2-Clause-Patent
// PongVtStream.h on the real clips: the format and samples that CoreMedia makes of them, as VideoToolbox sends them, must turn
// into the bytes that the clip holds. usage: vtreal CLIP...
#include <CoreMedia/CoreMedia.h>
#include <stdio.h>
#include <vector>
#include "PongVtStream.h"
extern "C" {
#include "vtreal.h"
}
static std::vector<uint8_t> plain(uint32_t codec,const uint8_t *p,size_t n,bool sets)     // only the parameter sets, or all but them; without markers, one kind of start code
{
    std::vector<uint8_t> o;
    if (codec==2) return {p,p+n};
    struct part part[64];
    const unsigned count=clip_parts(p,n,part,64);
    for (unsigned i=0;i<count;i++) {
        const int k=clip_kind(&part[i]);
        if (k==1 || (k==2)!=sets) continue;
        for (uint8_t v : {0,0,1}) o.push_back(v);
        o.insert(o.end(),part[i].p,part[i].p+part[i].n);
    }
    return o;
}
int main(int argc,char **argv)
{
    static vtstream::Format f;
    int bad=0;
    for (int i=1;i<argc;i++) {
        struct info c;
        if (!clip_load(argv[i],&c)) return 2;
        CMFormatDescriptionRef d=clip_format();
        CMBlockBufferRef b=nullptr;
        const OSStatus e=CMVideoFormatDescriptionCopyAsBigEndianImageDescriptionBlockBuffer(nullptr,d,0,nullptr,&b);
        if (e || !b) {printf("BAD  %s: no description %d\n",c.name,(int)e);bad++;continue;}
        const size_t n=CMBlockBufferGetDataLength(b);
        std::vector<uint8_t> v(n);
        CMBlockBufferCopyDataBytes(b,0,n,v.data());
        const int r=vtstream::format({v.data(),uint32_t(n)},f);
        bool good=!r && f.codec==c.codec && f.width==c.width && f.height==c.height && f.ten==(c.ten!=0);
        if (!good) printf("     %s: format %d: codec %u %ux%u ten %d full %d\n",c.name,r,unsigned(f.codec),f.width,f.height,f.ten,f.full);
        unsigned units=0,syncs=0,hidden=0;
        for (uint32_t u=0;good && u<c.units;u++) {
            CMSampleBufferRef s=clip_sample(u,d);
            CMBlockBufferRef data=CMSampleBufferGetDataBuffer(s);
            const size_t m=CMBlockBufferGetDataLength(data);
            std::vector<uint8_t> in(m),out(vtstream::annexb_room(f,uint32_t(m)));
            CMBlockBufferCopyDataBytes(data,0,m,in.data());
            vtstream::Unit t;
            good=vtstream::unit(f,{in.data(),uint32_t(m)},out.data(),uint32_t(out.size()),t);
            if (good) {
                std::vector<uint8_t> all;
                if (t.sync) all.insert(all.end(),f.sets,f.sets+f.sets_bytes);
                all.insert(all.end(),out.data(),out.data()+t.bytes);
                const uint8_t *was;uint32_t bytes;
                clip_unit(u,&was,&bytes);
                good=t.sync==clip_sync(u);
                for (int sets=0;sets<=(c.codec!=2 && t.sync);sets++) good&=plain(c.codec,all.data(),all.size(),sets)==plain(c.codec,was,bytes,sets);
                syncs+=t.sync;hidden+=t.hidden;
            }
            if (!good) printf("     %s: unit %u differs\n",c.name,u);
            units++;
            CFRelease(s);
        }
        bad+=!good;
        printf("%s  %s: %u units, %u to begin with, %u hidden, %u bytes of parameter sets\n",good ? "ok " : "BAD",c.name,units,syncs,hidden,f.sets_bytes);
    }
    return bad!=0;
}
