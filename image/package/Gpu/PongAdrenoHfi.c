/* SPDX-License-Identifier: GPL-2.0-only */
/* Numbers and orders of steps from Nothing's kernel for this chip.
 * Copyright (c) 2002,2007-2021, The Linux Foundation. All rights reserved.
 * Copyright (c) 2022 Qualcomm Innovation Center, Inc. All rights reserved.
 */
/* Derived from UniXNU AdrenoFirmware; Pong's vendor gen7_hfi/adreno_hfi.h
 * uses 17 header slots (210 dwords), three active queues, and queue data
 * after the table rounded to 16 bytes (848 bytes), not at the next page.
 * Reserved queue fields stay zero; debug priority is 40, not 10.
 */
#include "PongAdrenoHfi.h"
#if !defined(__aarch64__) || __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error Modern GMU HFI transport requires little-endian AArch64
#endif
#define WORDS 1024u
static void acquire(void){__asm__ volatile("dmb oshld":::"memory");}
static void publish(void){__asm__ volatile("dsb oshst":::"memory");}
static void complete(void){__asm__ volatile("dmb osh":::"memory");}
static PongAdrenoHfiStatus poison(PongAdrenoHfi *h,PongAdrenoHfiStatus status)
{h->poisoned=1;return status;}
static PongAdrenoHfiStatus valid(PongAdrenoHfi *h,unsigned q,volatile uint32_t **header,
    volatile uint32_t **data,uint32_t *read,uint32_t *write)
{
    if(!h || !h->shared || !h->notify || !h->iova || (h->iova&4095) ||
        ((uintptr_t)h->shared&4095))return PongAdrenoHfiInvalid;
    if(h->poisoned)return PongAdrenoHfiPoisoned;
    volatile uint32_t *m=h->shared;acquire();
    if(m[0]!=0 || m[1]!=210 || m[2]!=6 || m[3]!=12 || m[4]!=3 || m[5]!=3)
        return poison(h,PongAdrenoHfiCorrupt);
    volatile uint32_t *v=m+6+12*q;
    if(v[0]!=1 || v[1]!=h->iova+848+q*4096 || v[2]!=((q==2?0x2800:0xa00)|q) ||
        v[3]!=WORDS || v[4]!=0)return poison(h,PongAdrenoHfiCorrupt);
    *read=v[10];*write=v[11];acquire();
    if(*read>=WORDS || *write>=WORDS || (*read&3) || (*write&3))return poison(h,PongAdrenoHfiCorrupt);
    *header=v;*data=m+212+q*WORDS;return PongAdrenoHfiSuccess;
}
PongAdrenoHfiStatus PongAdrenoHfiInitializeStopped(PongAdrenoHfi *h,volatile uint32_t *shared,
    size_t bytes,uint64_t iova,void *cookie,int (*notify)(void *))
{
    if(!h || !shared || !notify || bytes!=16384 || ((uintptr_t)shared&4095) ||
        (uintptr_t)shared>UINTPTR_MAX-16383 || !iova || (iova&4095) || iova>UINT32_MAX-16383)
        return PongAdrenoHfiInvalid;
    for(unsigned i=0;i<4096;++i)shared[i]=0;
    shared[1]=210;shared[2]=6;shared[3]=12;shared[4]=3;shared[5]=3;
    for(unsigned q=0;q<3;++q) {
        volatile uint32_t *v=shared+6+12*q;
        v[0]=1;v[1]=(uint32_t)iova+848+q*4096;v[2]=(q==2?0x2800:0xa00)|q;v[3]=WORDS;
    }
    publish();
    *h=(PongAdrenoHfi){shared,(uint32_t)iova,0,0,0,cookie,notify,0,0,0,0};
    return PongAdrenoHfiSuccess;
}
PongAdrenoHfiStatus PongAdrenoHfiSend(PongAdrenoHfi *h,unsigned id,const uint32_t *payload,
    size_t words,uint32_t *wire_header)
{
    if(!wire_header || id>255 || words>254 || (words && !payload))return PongAdrenoHfiInvalid;
    volatile uint32_t *v,*data;uint32_t read,write;
    PongAdrenoHfiStatus status=valid(h,0,&v,&data,&read,&write);
    if(status!=PongAdrenoHfiSuccess)return status;
    if(h->pending_header)return PongAdrenoHfiBusy;
    unsigned count=(unsigned)words+1,padded=(count+3)&~3u;
    if(((read-write-1)&(WORDS-1))<padded)return PongAdrenoHfiNoSpace;
    uint32_t sequence=(h->sequence+1)%4095;
    uint32_t header=(sequence<<20)|(count<<8)|id;
    data[write]=header;
    for(unsigned i=0;i<words;++i)data[(write+1+i)&(WORDS-1)]=payload[i];
    for(unsigned i=count;i<padded;++i)data[(write+i)&(WORDS-1)]=UINT32_C(0xfafafafa);
    publish();v[11]=(write+padded)&(WORDS-1);publish();
    h->pending_header=header;h->sequence=sequence;*wire_header=header;
    if(h->notify(h->cookie))return poison(h,PongAdrenoHfiNotifyError);
    return PongAdrenoHfiSuccess;
}
static PongAdrenoHfiStatus pollMessage(int raw,PongAdrenoHfi *h,uint32_t *payload,size_t capacity,
    size_t *payload_words,uint32_t *error)
{
    if(!payload || capacity<16 || !payload_words || !error)return PongAdrenoHfiInvalid;
    *payload_words=0;*error=0;
    volatile uint32_t *v,*data;uint32_t read,write;
    PongAdrenoHfiStatus status=valid(h,1,&v,&data,&read,&write);
    if(status!=PongAdrenoHfiSuccess)return status;
    if(!h->pending_header)return PongAdrenoHfiInvalid;
    /* A ring holds at most WORDS/4 packets; each pass consumes one. */
    for(unsigned pass=0;pass<WORDS/4;++pass) {
        if(read==write)return PongAdrenoHfiEmpty;
        uint32_t packet[19];uint32_t header=data[read];unsigned count=(header>>8)&255;
        unsigned available=(write-read)&(WORDS-1),padded=(count+3)&~3u;
        if(!count || count>19 || padded>available)return poison(h,PongAdrenoHfiCorrupt);
        for(unsigned i=0;i<count;++i)packet[i]=data[(read+i)&(WORDS-1)];
        complete();
        const int firmware_error=(header&255)==100;
        const int match=!firmware_error && ((header>>16)&15)==1 && count>=3 &&
            ((packet[1]^h->pending_header)&0xfff000ffu)==0;
        if(!match) {
            if(count<2)return poison(h,PongAdrenoHfiCorrupt);
            if(!h->skipped++) {h->skipped_header=header;h->skipped_ret=packet[1];h->skipped_code=count>2?packet[2]:0;}
            read=(read+padded)&(WORDS-1);v[10]=read;publish();
            continue;
        }
        if(raw) {
            for(unsigned i=0;i<count;++i)payload[i]=packet[i];
            complete();v[10]=(read+padded)&(WORDS-1);publish();
            h->pending_header=0;*payload_words=count;
            return PongAdrenoHfiSuccess;
        }
        if(packet[2]) {
            *error=packet[2];
            /* A negative blocking vote ACK still completes this transaction.
             * Leave the ring usable for exactly the worker's boot fallback.
             * The same for FEATURE_CTRL: a refused feature is just not there.
             * Cold-start callers still poison the session on failure. */
            if((h->pending_header&0xfffffu)==0x41eu || (h->pending_header&0xfffffu)==0x40bu) {
                v[10]=(read+padded)&(WORDS-1);publish();
                h->pending_header=0;
                return PongAdrenoHfiFirmwareError;
            }
            return poison(h,PongAdrenoHfiFirmwareError);
        }
        /* Copy only the checked matching response, never padding. This is not
         * cryptographic authentication of firmware or its response. */
        for(unsigned i=3;i<count;++i)payload[i-3]=packet[i];
        complete();v[10]=(read+padded)&(WORDS-1);publish();
        h->pending_header=0;*payload_words=count-3;return PongAdrenoHfiSuccess;
    }
    return poison(h,PongAdrenoHfiCorrupt);
}
PongAdrenoHfiStatus PongAdrenoHfiPoll(PongAdrenoHfi *h,uint32_t *payload,size_t capacity,
    size_t *payload_words,uint32_t *error)
{
    return pollMessage(0,h,payload,capacity,payload_words,error);
}
PongAdrenoHfiStatus PongAdrenoHfiDebugPoll(PongAdrenoHfi *h,uint32_t out[19],size_t *count)
{
    uint32_t error;
    return pollMessage(1,h,out,19,count,&error);
}
PongAdrenoHfiStatus PongAdrenoHfiExchange(PongAdrenoHfi *h,unsigned id,const uint32_t *input,
    size_t words,unsigned budget,int (*wait_once)(void *),uint32_t *output,
    size_t capacity,size_t *count,uint32_t *error)
{
    if(!budget || budget>1048576 || !output || capacity<16 || !count || !error)
        return PongAdrenoHfiInvalid;
    *count=0;*error=0;uint32_t header;
    PongAdrenoHfiStatus status=PongAdrenoHfiSend(h,id,input,words,&header);
    if(status!=PongAdrenoHfiSuccess)return status;
    for(unsigned i=0;i<budget;++i) {
        status=PongAdrenoHfiPoll(h,output,capacity,count,error);
        if(status!=PongAdrenoHfiEmpty)return status;
        if(i+1<budget && wait_once && wait_once(h->cookie))return poison(h,PongAdrenoHfiWaitError);
    }
    return poison(h,PongAdrenoHfiTimeout);
}


/* Only after the bounded vote wait. A missing reply may have left a high
 * vote in effect. If firmware consumed the command and both queues are
 * intact, order ONE new blocking boot vote behind it. Never reset indices,
 * reuse its sequence number, or send another performance request. Poll
 * already discards replies for previous sequences. */
PongAdrenoHfiStatus PongAdrenoHfiRestoreBoot(PongAdrenoHfi *h,uint32_t *header)
{
    volatile uint32_t *v,*data;
    uint32_t read,write;
    for(unsigned q=0;q<2;q++) {
        PongAdrenoHfiStatus status=valid(h,q,&v,&data,&read,&write);
        if(status)return status;
        if(!q && read!=write)return PongAdrenoHfiBusy;
    }
    if(h->pending_header && (h->pending_header&0xfffffu)!=0x41eu)return PongAdrenoHfiBusy;
    h->pending_header=0;
    const uint32_t boot[3]={1,2,2};
    return PongAdrenoHfiSend(h,30,boot,3,header);
}
