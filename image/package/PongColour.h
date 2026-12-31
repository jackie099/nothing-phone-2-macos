// SPDX-License-Identifier: BSD-2-Clause-Patent
// The colours that macOS asks for (Night Shift, the colour filters and Invert colours of the accessibility settings) in the words of the display controller's own
// matrix, PCC version 4 of DSPP 0, right behind the mixer. Registers as in Linux (dpu_hw_dspp.c, sm8450) and in the
// vendor driver (sde_hw_color_processing_v1_7.c).
#pragma once
#include <stdint.h>
namespace PongColour {
constexpr unsigned Base=0xae54000,Length=0x4000,Pcc=0x2700; // DSPP 0 is at 0xae55000, its matrix 0x1700 further on
constexpr unsigned Words=0x64/4,Add=4,Place=9; // enable, three constants, nine factors, products. macOS calls this matrix 9
constexpr unsigned FlushPart=0x13c,PartPcc=1u<<4,FlushDspp=1u<<29;
struct Matrix {
    uint32_t add[3],word[9]; // one constant for each output; S3.15 factors [input][output], as measured on the phone
    bool operator==(const Matrix &o) const {
        for(unsigned i=0;i<9;i++)if(word[i]!=o.word[i] || add[i/3]!=o.add[i/3])return false;
        return true;
    }
};
constexpr Matrix Plain={{0,0,0},{0x8000,0,0,0,0x8000,0,0,0,0x8000}};
constexpr uint32_t One=1023*32; // the constant that is full brightness; it is a signed 16-bit field, so 0x8000 is black
// As macOS sends it: S31.32 factors for linear light. The filter comes after Night Shift.
struct Wish {
    int64_t night[9],filter[9];
    bool inverse;
};
// This panel's own white is bluish (0.303, 0.315). With these shares of green and blue, in 16.16 numbers, it is D65: from the sRGB and the P3 table of
// Android's calibration (docs/colours.md).
constexpr uint32_t White[3]={65536,64833,58011},Bare[3]={65536,65536,65536};
constexpr int64_t Unity=1ll<<32;
constexpr Wish Nothing={{Unity,0,0,0,Unity,0,0,0,Unity},{Unity,0,0,0,Unity,0,0,0,Unity},false};
// x^(-6/11), which is x^(1/2.2-1), for 16.16 numbers from 1/64 on. The logarithm by squaring, the power by its series.
constexpr uint32_t lift(uint32_t x) {
    if(x<1024)x=1024;
    const int top=31-__builtin_clz(x);
    uint64_t m=uint64_t(x)<<(31-top);
    int64_t y=int64_t(top-16)*65536;
    for(int64_t bit=1<<15;bit;bit>>=1) {
        m=m*m>>31;
        if(m>>32){m>>=1;y+=bit;}
    }
    y=-y*6/11;
    const int whole=int(y>>16);
    const uint64_t f=uint64_t(y&65535);
    constexpr uint32_t series[]={630,3638,15743,45426,65536};
    uint64_t p=87;
    for(uint32_t next:series)p=next+(p*f>>16);
    return uint32_t(whole<0?p>>-whole:p<<whole);
}
constexpr int64_t held(int64_t v,int64_t most) {return v>most?most:v<-most?-most:v;}
// The controller only sees encoded values, so each line is multiplied by its sum^(1/2.2-1): exact for every grey, and the
// first-order form of the linear matrix for the colours around it. Inverted, the picture is turned around first. The panel's white comes last.
constexpr Matrix carried(const Wish &wish,const uint32_t (&panel)[3]=Bare) {
    Matrix out={};
    for(unsigned row=0;row<3;row++) {
        int64_t part[3],sum=0,white=0;
        for(unsigned i=0;i<3;i++) {
            int64_t v=0;
            for(unsigned k=0;k<3;k++)v+=held(wish.filter[3*row+k]>>16,8<<16)*held(wish.night[3*k+i]>>16,8<<16)>>16;
            part[i]=held(v*panel[row]>>16,8<<16);
            sum+=part[i];
        }
        const int64_t by=sum>0?lift(uint32_t(sum)):65536;
        for(unsigned i=0;i<3;i++) {
            const int64_t v=held((part[i]*by+65536)>>17,0x1ffff);
            white+=v;
            out.word[3*i+row]=uint32_t(wish.inverse?-v:v)&0x3ffff;
        }
        if(wish.inverse)out.add[row]=uint32_t(white<0?0:white>0x8000?One:white*One/0x8000);
    }
    return out;
}
}
