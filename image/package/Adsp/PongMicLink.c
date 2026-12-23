// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "PongMicLink.h"
#include <string.h>

static bool change(unsigned *x,unsigned a,unsigned b)
{
    return __atomic_compare_exchange_n(x,&a,b,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
}
static void knock(const struct mic_link *l)
{
    void (*k)(void)=MIC_GET(l->knock);
    if (k) k();
}

struct mic_link_short mic_link_short;

// ---- Worker ----
static void answered(struct mic_link *l,enum mic_result r)
{
    l->result=r;
    change(&l->state,MicSent,MicAnswered);              // unless the asker has just given up
}
static void trouble(struct mic_link *l,unsigned what,uint32_t token,uint32_t status)
{
    if (MIC_GET(l->fault)) return;
    l->fault_token=token;l->fault_status=status;
    MIC_SET(l->fault,what);
}
static void read_done(struct mic_link *l,int type,const ArAnswer *a,uint64_t now)
{
    const unsigned done=l->done;
    // They come back in the order they went out. Anything else is not counted, so the DSP is taken to hold its buffers still.
    if (type!=ArReadDone || done==l->sent || a->token!=l->first+done || a->handle!=l->handle ||
        a->address!=MIC_DSP+done%MIC_SLOTS*MIC_STRIDE) {
        trouble(l,MicFlowOrder,a->token,a->status);
        return;
    }
    // What ar_parse() calls the offset is the time in us on this DSP: its answer has no offset, 14 words instead of the 15 in Linux.
    // The DSP hands a buffer back early when the time jumps, as after a start: the first one has 2 ms.
    const uint32_t bytes=a->data_bytes;
    if (a->status || !bytes || bytes>MIC_BYTES || bytes%2) {
        l->returned++;                  // usual when the graph stops, wrong while it runs
        if (MIC_GET(l->flow)==MicFlowOn) trouble(l,MicFlowStatus,a->token,a->status ? a->status : bytes);
    } else {
        if (bytes!=MIC_BYTES) {mic_link_short.count++;mic_link_short.bytes=bytes;mic_link_short.token=a->token;}
        if (!l->fault && l->memory) {
            const int16_t *p=l->memory+done%MIC_SLOTS*(MIC_STRIDE/2);
            mic_hw_fresh(p,MIC_BYTES);
            mic_sound_put(&l->sound,p,bytes/2,now);
        }
    }
    MIC_SET(l->done,done+1);
}
bool mic_link_receive(struct mic_link *l,const uint8_t *p,uint32_t n,uint64_t now)
{
    GprPacket g;
    ArAnswer a;
    if (gpr_decode(p,n,&g)!=GprOk || g.size!=n || g.header_bytes!=GPR_HEADER_BYTES ||
        g.src_domain!=GPR_DOMAIN_ADSP || g.dst_domain!=GPR_DOMAIN_APPS) return false;
    if (g.dst_port!=MIC_PORT && !((g.dst_port==AR_PRM_IID || g.dst_port==AR_APM_IID) && (g.token&0xf0000000u)==MIC_TOKEN)) return false;
    const int type=ar_parse(p,n,&a);
    if (g.opcode==AR_OP_READ_DONE) {read_done(l,type,&a,now);return true;}
    if (MIC_GET(l->state)!=MicSent || l->kind!=MicPacket || g.token!=l->token || g.dst_port!=l->src || g.src_port!=l->dst) return true;
    switch (type) {
    case ArBasicResult:
        if (a.result_opcode!=l->opcode) return true;
        // These answer twice: "taken", then the result itself.
        if (!a.status && (l->opcode==AR_OP_MEM_MAP || l->opcode==GPR_OP_APM_GET_SPF_STATE || l->opcode==AR_OP_PRM_REQUEST ||
                          l->opcode==AR_OP_PRM_RELEASE)) return true;
        break;
    case ArMapped:
        if (l->opcode!=AR_OP_MEM_MAP) return true;
        if (!a.handle) a.status=~0u;
        break;
    case ArFrameworkState:
        if (l->opcode!=GPR_OP_APM_GET_SPF_STATE) return true;
        a.status=a.status==1 ? 0 : ~0u;                 // 1 is ready
        break;
    case ArPrmDone:
        if (a.opcode!=(l->opcode==AR_OP_PRM_REQUEST ? AR_OP_PRM_REQUEST_DONE : AR_OP_PRM_RELEASE_DONE) ||
            (l->opcode!=AR_OP_PRM_REQUEST && l->opcode!=AR_OP_PRM_RELEASE)) return true;
        break;
    default:
        return true;
    }
    l->answer=a;
    answered(l,a.status ? MicRefused : MicOk);
    return true;
}
unsigned mic_link_job(struct mic_link *l)
{
    return change(&l->state,MicWanted,MicSent) ? l->kind : 0;
}
void mic_link_did(struct mic_link *l,bool ok) {answered(l,ok ? MicOk : MicRefused);}
static bool flowing(struct mic_link *l)
{
    switch (MIC_GET(l->flow)) {
    case MicFlowOn:break;
    case MicFlowStart:
        // Not one of the old buffers can be taken for a new one: the tokens go on where they stopped.
        l->first+=l->sent;
        if (l->first<MIC_READ_TOKEN || l->first>=0x3f000000u) l->first=MIC_READ_TOKEN;
        l->returned=l->fault_token=l->fault_status=0;
        MIC_SET(l->sent,0);MIC_SET(l->done,0);
        MIC_SET(l->fault,MicFlowFine);
        mic_sound_begin(&l->sound);
        if (!change(&l->flow,MicFlowStart,MicFlowOn)) return false;
        break;
    case MicFlowStop:MIC_SET(l->flow,MicFlowOff);return false;
    default:return false;
    }
    return !l->fault && l->sent-l->done<MIC_SLOTS;
}
uint32_t mic_link_next(struct mic_link *l,uint8_t out[GPR_MAX_PACKET])
{
    l->asking=change(&l->state,MicAsked,MicSending) || MIC_GET(l->state)==MicSending;
    if (l->asking) {
        memcpy(out,l->packet,l->bytes);
        return l->bytes;
    }
    if (flowing(l))
        return ar_read(out,GPR_MAX_PACKET,MIC_PORT,l->first+l->sent,MIC_DSP+l->sent%MIC_SLOTS*MIC_STRIDE,l->handle,MIC_BYTES);
    return 0;
}
void mic_link_sent(struct mic_link *l,bool ok)
{
    if (l->asking) {                    // unless the asker has given up meanwhile
        if (!ok) l->result=MicUnsent;
        change(&l->state,MicSending,ok ? MicSent : MicAnswered);
    } else if (ok) MIC_SET(l->sent,l->sent+1);
    else trouble(l,MicFlowSend,l->first+l->sent,0);
}
void mic_link_online(struct mic_link *l,bool on) {MIC_SET(l->online,on);}

// ---- Microphone ----
bool mic_link_begin(struct mic_link *l)
{
    if (MIC_GET(l->state)==MicLostForEver) return false;
    MIC_SET(l->lost,0);
    MIC_SET(l->hot,1);
    knock(l);
    return true;
}
void mic_link_end(struct mic_link *l) {MIC_SET(l->hot,0);}
bool mic_link_ask(struct mic_link *l,unsigned kind,const uint8_t *p,uint32_t n)
{
    GprPacket g={0};
    if (MIC_GET(l->state)!=MicIdle || n>sizeof l->packet) return false;
    if (kind==MicPacket && (gpr_decode(p,n,&g)!=GprOk || g.size!=n)) return false;
    if (n) memcpy(l->packet,p,n);
    l->kind=kind;l->bytes=n;
    l->opcode=g.opcode;l->token=g.token;l->src=g.src_port;l->dst=g.dst_port;
    MIC_SET(l->state,kind==MicPacket ? MicAsked : MicWanted);
    knock(l);
    return true;
}
static bool take_back(struct mic_link *l) {return change(&l->state,MicAsked,MicIdle) || change(&l->state,MicWanted,MicIdle);}
// True when it is over, one way or the other.
bool mic_link_ready(struct mic_link *l,enum mic_result *r,ArAnswer *a)
{
    if (MIC_GET(l->state)==MicAnswered) {
        *r=(enum mic_result)l->result;
        if (l->kind==MicPacket) *a=l->answer;
        MIC_SET(l->state,MicIdle);
        return true;
    }
    if (MIC_GET(l->online) && !MIC_GET(l->lost)) return false;
    *r=take_back(l) ? MicUnsent : MicGone;
    if (*r==MicGone) MIC_SET(l->state,MicLostForEver);
    return true;
}
// Time is up.
enum mic_result mic_link_give_up(struct mic_link *l)
{
    if (take_back(l)) return MicUnsent;
    if (change(&l->state,MicSending,MicLostForEver) || change(&l->state,MicSent,MicLostForEver)) return MicSilent;
    return MicOk;                       // the answer came at this very moment: ask mic_link_ready() again
}
void mic_link_flow(struct mic_link *l,uint32_t handle)
{
    l->handle=handle;
    MIC_SET(l->flow,MicFlowStart);
    knock(l);
}
void mic_link_stop(struct mic_link *l)
{
    MIC_SET(l->flow,MicFlowStop);
    knock(l);
}
bool mic_link_empty(const struct mic_link *l) {return MIC_GET(l->flow)==MicFlowOff && MIC_GET(l->done)==MIC_GET(l->sent);}
