// SPDX-License-Identifier: BSD-2-Clause-Patent
// Between two threads. Only the ADSP worker (Adsp.cpp) may use the link to the DSP. The microphone's thread leaves one request at a
// time here and the worker sends it, brings the answer back, and keeps the empty sound buffers going out. Plain C, no kernel calls,
// tested in tests/media/mic against a model of the DSP.
#pragma once
#include "ShengGpr.h"
#include "ShengAudioReach.h"
#include "PongMicSound.h"
#ifdef __cplusplus
extern "C" {
#endif

// Our own port, so that the speaker's packets (0x2001) and ours never meet. Two services answer on their own numbers, 1 and 2, there
// the token tells: ours are 0x2xxxxxxx, the speaker counts up from 1.
#define MIC_PORT 0x2002u
#define MIC_TOKEN 0x20000000u
#define MIC_READ_TOKEN 0x30000000u
// One page of the processor holds 16 buffers of 10 ms. The DSP sees it at MIC_IOVA, 1 MiB above the speaker's pages, and may write
// only there. 16 buffers and the speaker's 4 are all the intents the channel has for answers.
#define MIC_SLOTS 16u
#define MIC_BYTES (2*MIC_FRAMES)
#define MIC_STRIDE 1024u
#define MIC_MEMORY 16384u
#define MIC_IOVA 0x90100000ull
#define MIC_DSP (MIC_IOVA|1ull<<32)

// Wanted (a job for the worker) and Asked (a packet for the DSP): the worker has not looked yet, so it can be taken back. It reads the
// question only after it has moved the state on. Sending: it waits for room on the link. Lost for ever: an answer that never came. After
// that nobody knows what the DSP still holds, and nothing more is asked until a reboot.
enum mic_ask {MicIdle, MicWanted, MicAsked, MicSending, MicSent, MicAnswered, MicLostForEver};
enum mic_kind {MicPacket, MicAttach, MicDetach};
enum mic_result {MicOk, MicRefused, MicUnsent, MicSilent, MicGone};
enum mic_flow {MicFlowOff, MicFlowOn, MicFlowStart, MicFlowStop};       // Start and Stop are wishes, the worker makes them On and Off
enum mic_flow_fault {MicFlowFine, MicFlowOrder, MicFlowStatus, MicFlowSend};
struct mic_link {
    unsigned hot;                       // the microphone is at work: without the DSP's doorbell the worker looks every 2 ms
    void (*knock)(void);                // wakes the worker after a request, if set
    unsigned online,lost;               // the worker runs and the DSP answers; the channel closed while hot
    unsigned state,kind,bytes,result;
    bool asking;                        // the worker's: what mic_link_next() gave last was a question, not a sound buffer
    uint32_t opcode,token,src,dst;
    uint8_t packet[GPR_MAX_PACKET];
    ArAnswer answer;
    // The sound buffers. Buffer n has token first+n and lies in slot n modulo 16. The DSP holds those from done to sent.
    // The worker alone writes all of this, and `sound` too, except flow, handle and sound.mode.
    unsigned flow,sent,done,fault,returned;     // returned: came back empty, after a stop
    uint32_t first,handle,fault_token,fault_status;
    const int16_t *memory;
    struct mic_sound sound;
};

// Buffers that came back with less than 10 ms since the boot, and the last of them.
struct mic_link_short {unsigned count,bytes;uint32_t token;};
extern struct mic_link_short mic_link_short;

// ---- The worker's side ----
bool mic_link_receive(struct mic_link *l,const uint8_t *p,uint32_t n,uint64_t now);     // true: it was for us
unsigned mic_link_job(struct mic_link *l);                      // MicAttach or MicDetach is wanted, 0 if not
void mic_link_did(struct mic_link *l,bool ok);
uint32_t mic_link_next(struct mic_link *l,uint8_t out[GPR_MAX_PACKET]);     // the next packet to send, 0 if none
void mic_link_sent(struct mic_link *l,bool ok);                 // it left, or can never leave
void mic_link_online(struct mic_link *l,bool on);
// ---- The microphone's side ----
bool mic_link_begin(struct mic_link *l);                        // a run starts
void mic_link_end(struct mic_link *l);
bool mic_link_ask(struct mic_link *l,unsigned kind,const uint8_t *p,uint32_t n);
bool mic_link_ready(struct mic_link *l,enum mic_result *r,ArAnswer *a);
enum mic_result mic_link_give_up(struct mic_link *l);
void mic_link_flow(struct mic_link *l,uint32_t handle);         // the buffers go out from now on
void mic_link_stop(struct mic_link *l);                         // no new ones
bool mic_link_empty(const struct mic_link *l);                  // the worker has stopped and the DSP holds none
// The buffer is ours again: forget what the caches had of it. In PongMic.cpp, and in the tests.
void mic_hw_fresh(const void *p,size_t bytes);
#ifdef __cplusplus
}
#endif
