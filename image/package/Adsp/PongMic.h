// SPDX-License-Identifier: BSD-2-Clause-Patent
// The microphones of the Nothing Phone (2): rails and codec reset, LPASS clocks, the SoundWire bus to the WCD9385 codec, its ADC, the
// TX macro, and a capture graph on the audio DSP. Everything is off until kern.pong_mic asks. Parts go up in the order of the table
// in PongMicCore.c and come down in the opposite order, whatever stopped them. See notes/next/mic/README.md.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "PongMicLink.h"
#ifdef __cplusplus
extern "C" {
#endif

// ---- Registers: seven blocks, and only the offsets in PongMicCore.c's list ----
enum mic_window {MicTlmm, MicRsc, MicDb, MicLpi, MicVa, MicTx, MicSwr, MicWindows};
struct mic_page {uint8_t window; uint32_t pa,bytes;};
#define MIC_PAGES 9
extern const uint32_t mic_base[MicWindows];
extern const char *const mic_window_name[MicWindows+1];
extern const struct mic_page mic_pages[MIC_PAGES];
bool mic_allowed(unsigned window,uint32_t offset,bool write);

// The codec's reset is GPIO 43. Its page holds 40 to 43 only. 28 to 31 and 36 to 39 belong to the secure world: touching them resets the phone.
#define MIC_TLMM 0x0f100000u
#define MIC_RESET_PIN 43u
#define MIC_RESET_PAGE ((MIC_TLMM+0x1000u*MIC_RESET_PIN)&~0x3fffu)
_Static_assert(MIC_RESET_PAGE==MIC_TLMM+0x1000u*40,"only GPIO 40 to 43 are mapped");

// ---- From PongMic.cpp, or from the test's model of the hardware ----
bool mic_hw_open(void);                                         // maps the pages
int mic_hw_read(unsigned window,uint32_t offset,uint32_t *value);       // nonzero after an abort
int mic_hw_write(unsigned window,uint32_t offset,uint32_t value);
void mic_hw_us(unsigned us);
void mic_hw_ms(unsigned ms);
uint64_t mic_hw_ns(void);
const char *mic_hw_stop(void);                                  // why the microphone may not start now, or NULL
bool mic_hw_lease(void);                                        // the RPMh slots, shared with Wi-Fi and the camera
void mic_hw_unlease(void);
void mic_hw_say(const char *what);                              // console and the record that survives a reset, before anything new is touched

// ---- State ----
enum mic_level {MicOff, MicLook, MicPower, MicBus, MicCodec, MicGraph, MicListen, MicServe};
enum {MicRails=2, MicInputs=3, MicPins=5};                      // four LPI pins and their slew register
struct mic_stop {const char *phase,*why; uint8_t window; uint32_t reg,got,want;};
struct mic_state {
    struct mic_link *link;
    // settings, see mic_set()
    unsigned input,gain,ms;
    int boost;
    // the run
    const char *phase;
    unsigned passed,level;                                      // highest level that has worked; the one asked for last
    uint32_t up;                                                // what has been taken, one bit per part
    bool bad,lowering,blind,stuck;                              // blind: LPASS must not be touched. stuck: the DSP may hold something
    bool owing;                                                 // buffers did not come back in this run
    struct mic_stop first,down;
    unsigned runs,took_ms;
    // votes
    unsigned tcs_lost;
    uint32_t rail[MicRails],vote[MicRails][3],now[MicRails][3];
    bool looked;
    // before and after
    uint32_t reset_cfg,reset_io,pin[MicPins];
    // SoundWire and codec
    unsigned rd_id,wr_id,depth,device,odd;
    uint32_t version,id[2],chip,odd_reg,odd_got,odd_want;
    // DSP
    uint32_t token,handle;
    uint8_t packet[GPR_MAX_PACKET];
    unsigned done_seen; uint64_t done_ns;                       // the last sign of life of the stream
    struct mic_numbers numbers;
    uint64_t frames,nonzero;
};
struct mic_input {const char *name; uint8_t adc,micbias,port,mask,mux;};
extern const struct mic_input mic_inputs[MicInputs];
// Codec 27 dB (Linux: 15) and macro 16 dB: at the middle of macOS's slider a voice then moves its level meter. The noise is the room's
// at every step, so nothing is lost.
#define MIC_DEFAULTS .gain=18,.boost=16,.ms=2000

enum mic_option {MicInput, MicGain, MicBoost, MicTime};
int mic_get(const struct mic_state *m,unsigned option);
bool mic_set(struct mic_state *m,unsigned option,int value);    // false: out of range
// One operation from beginning to end: up to `level`, a check, and everything back. 0 or an errno, never EAGAIN.
int mic_run(struct mic_state *m,unsigned level);
bool mic_raise(struct mic_state *m,unsigned level);             // stops at the first trouble, see m->first
bool mic_lower(struct mic_state *m);
const char *mic_sick(struct mic_state *m);                      // while it streams: NULL when all is well
// Text. None of it needs a lock: every string in the state is a constant.
void mic_summary(const struct mic_state *m,char *out,size_t size);
void mic_detail(const struct mic_state *m,char *out,size_t size);

// ---- For Core Audio: raised by a client's start, lowered a little after its stop ----
enum {MIC_LINGER_MS=4000, MIC_RETRY_MS=2000, MIC_TRIES=3};
struct mic_server {
    unsigned enabled,playing,awake,starts;                      // set from outside
    // the thread's own
    bool raised;
    unsigned seen,tries,served;
    uint64_t raised_at,idle_at,retry_at;                        // ms
    const char *trouble;
};
unsigned mic_serve(struct mic_state *m,struct mic_server *s);    // one look; returns ms until the next, 0 to wait for a change

// ---- Between PongMicControl.c, MicService.h, PongMic.cpp and the worker ----
struct mic_link *pong_mic_link(void);
extern unsigned pong_mic_quiet;                                 // no lines for every part: it has worked before, and apps use it
bool pong_mic_publish(PongMicPCM **ring);                       // the service for Core Audio; the ring stays the same until reboot
void pong_mic_kick(void);
void pong_mic_start(uint64_t origin_ns,unsigned *seed);
void pong_mic_stop(void);
void pong_mic_awake(bool on);                                   // off: waits up to 2 s until the microphone is down
bool pong_mic_authorized(void);                                 // the calling process is Core Audio's own
#ifdef __cplusplus
}
#endif
