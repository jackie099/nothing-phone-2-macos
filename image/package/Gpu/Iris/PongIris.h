// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pong video decoder: the iris block (VPU 2) of SM8475, step by step. notes/next/iris/README.md has the plan and the live test.
// Register facts come from the stock Cape device tree and from Linux 7.3 (videocc-sm8450.c, gcc-sm8450.c, clk-alpha-pll.c, clk-rcg2.c,
// gdsc.c, iris_vpu_common.c, iris_vpu2.c, iris_firmware.c); no code of these was taken into the PongIris files.
// The message layer is another matter: Iris*.c, QcomIris*.h and iris_*.[ch] are UniXNU's port of the Linux driver, GPL-2.0-only.
//
// Decoder only. An encoder session hangs this firmware and resets the phone. No file here knows how to start one: the numbers of
// the encoder's codecs are not in the headers, and qcom_iris_decoder_only() in IrisCore.c looks at every message once more.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#define IRIS_ASSERT static_assert
#else
#define IRIS_ASSERT _Static_assert
#endif

// Register blocks. Offsets are from these bases, and only the pages listed in iris_pages are ever mapped.
// 0xb2000 and 0xb2014 of the video block belong to TrustZone and abort: they are in no list, like everything else that is not used.
enum iris_window {IrisGcc, IrisCc, IrisVpu, IrisRsc, IrisDb, IrisSmmu, IrisWindows};
struct iris_page {uint8_t window; uint64_t pa; uint32_t bytes;};
extern const uint64_t iris_base[IrisWindows];
extern const char *const iris_window_name[IrisWindows];
#define IRIS_PAGES 10
extern const struct iris_page iris_pages[IRIS_PAGES];
// The complete list of registers this code can touch. Checked before every access, here and again next to the hardware.
bool iris_allowed(unsigned window,uint32_t offset,bool write);
bool iris_allowed_wide(unsigned window,uint32_t offset);        // the two table base registers of our own context

// Each adds one kind of access and is refused until all before it passed in this boot. From Pll on everything is undone at the end.
// Streams: the clip through the code that serves programs (PongIrisServe.h). Damage: the same with a damaged copy next to it.
enum iris_op {IrisOpLook=1, IrisOpVotes, IrisOpClocks, IrisOpPll, IrisOpController, IrisOpCore, IrisOpFirmware, IrisOpTalk, IrisOpDecode, IrisOpStreams, IrisOpDamage, IrisOps};

// ---- Memory that the firmware sees ----
#define IRIS_CPU_PAGE 16384u
#define IRIS_LEAF 4096u
#define IRIS_CARVEOUT 0x9fd00000ull             // the firmware's own memory, outside of what macOS was given
#define IRIS_CARVEOUT_BYTES 0x700000u
#define IRIS_TABLE_MEMORY (4u<<20)              // 1024 page tables: one of level 1, four of level 2, the rest maps 2 MiB each: 2 GiB of addresses
#define IRIS_MOST_BUFFERS 512u
// Wired at a time, for all streams: two of 4K with 10 bits, each with what iris_kind_memory says (553 MiB; 624 at 4096x2304). The rest is for the queues.
// Most of it only the block sees: XNU maps at most 1.5 GiB of such memory into the kernel, for all its drivers together.
#define IRIS_STREAM_MEMORY (1280ull<<20)
#define IRIS_MOST_MEMORY (IRIS_STREAM_MEMORY+(16ull<<20))
// The global SMMU state that all drivers of this port expect (PongSmmu.h). Checked against it in PongIris.cpp.
#define IRIS_SMMU_CR0 0x200406u
#define IRIS_SMMU_CR0_MASK (~(0xfu<<16))

// ---- What is uploaded: the firmware of this phone, checked by size and SHA-256, and a test clip ----
#define IRIS_FIRMWARE_BYTES 2024040u
#define IRIS_FIRMWARE_SHA256 {0x44,0x5b,0x8e,0x0f,0xb9,0xb1,0x52,0xdb,0x4e,0x1b,0x37,0xcc,0x3c,0x73,0x97,0xd7, \
    0xf2,0x2e,0x62,0x0e,0x9c,0x8c,0xcd,0x85,0x87,0x70,0x43,0xbb,0x25,0x56,0xb2,0x67}
// Made by notes/next/iris/tools/make_clip.py: this header, `units` pairs {offset, bytes} of access units in decoding order (from the
// start of the file), `frames` CRC-32 of the visible picture in display order (luma, then chroma, as NV12 or P010), the access units.
#define IRIS_CLIP_MAGIC 0x31564950u             // "PIV1"
#define IRIS_CLIP_MOST (48u<<20)
#define IRIS_CLIP_UNITS 1200u
struct iris_clip {uint32_t magic,bytes,codec,width,height,ten_bit,units,frames;};       // codec: 0 H.264, 1 HEVC, 2 VP9
struct iris_unit {uint32_t offset,bytes;};
// Borrowed until the next call. NULL: none. A clip is looked through completely; false: it is not used.
void iris_use_firmware(const uint8_t *data);
bool iris_use_clip(const uint8_t *data,uint32_t bytes);

// ---- Settings, for the next operation ----
enum iris_option {IrisRate, IrisDebug, IrisOptions};            // core clock in MHz: 240, 338 or 366; firmware messages, bits of kind
bool iris_set(unsigned option,uint32_t value);
uint32_t iris_get(unsigned option);
void iris_stop(void);                                           // ends a decode early, from any thread

// ---- Everything a power-up can change, in the order in which it is shown ----
#define IRIS_ITEM_LIST(X) \
    X(Mxc,"mxc.lvl vote") X(Mm1,"MM1 vote") X(GccAhb,"gcc_video_ahb") X(GccXo,"gcc_video_xo") X(CcAhb,"video_cc_ahb") X(CcXo,"video_cc_xo") \
    X(CcSleep,"video_cc_sleep") X(GccAxi,"gcc_video_axi0") X(Pll,"PLL0") X(Rcg,"rcg mvs0") X(ClkCtl,"clk mvs0c") X(ClkCore,"clk mvs0") \
    X(Ctl,"power MVS0C") X(Core,"power MVS0") X(Route,"smmu route") X(Firmware,"firmware")
enum iris_item {
#define X(name,text) IrisItem##name,
    IRIS_ITEM_LIST(X)
#undef X
    IrisItems
};
// Raised: stays on until reboot on purpose: the two votes, and the five bus clocks (which Linux never turns off either) if they were off.
// Lost: not known to be back, no more power-ups this boot.
enum iris_end {IrisUntouched, IrisRestored, IrisRaised, IrisLost};
struct iris_item_state {bool known, touched; uint8_t end; uint32_t before[4], now[4];};
struct iris_stop_at {const char *phase, *why; uint8_t window; uint32_t reg, got, want;};

enum iris_vote {IrisVoteMxc, IrisVoteMmcx, IrisVoteMm1, IrisVotes};
#define IRIS_PLL_WORDS 15
#define IRIS_LOOK 7
#define IRIS_LOG 6144
struct iris_decode {                    // the last decode
    bool ran, stopped;
    uint32_t codec, width, height, units, frames;               // of the clip
    uint32_t queued, taken, shown, good, bad, errors, empty, first_bad;
    uint32_t coded_width, coded_height, out_width, out_height, out_bytes, out_count;
    uint32_t bit_depth, got, want, settings, last_error;        // got, want: CRC of the first wrong picture
    uint32_t colour_line;               // the colour half of a picture starts at this line of its buffer
    uint64_t begin_ns, first_ns, end_ns, crc_ns;
};
#define IRIS_STREAMS 4u
#define IRIS_EMPTIES 8
struct iris_empty {uint64_t stamp; uint32_t flags, type, after;};       // a buffer that came back without a picture, after so many with one
#define IRIS_PARTS 7
struct iris_check {                     // operations 10 and 11: how far each part came
    unsigned part; const char *name;
    struct {uint32_t pictures, right, twice, strange, broken, late;} part_of[IRIS_PARTS];   // late: came after one that was fed later
    uint32_t again, kept;               // begun again after a drain, and the firmware's reference buffers that did not come back then
    bool decode_order, reordered;       // every picture left in the order it was fed; and that is not the order of display
    uint32_t taken, given;              // buffers mapped and unmapped while the firmware ran
    uint32_t open_us, close_us, stream_error;
};
struct iris_state {
    unsigned op, passed;                // last operation, passed since boot (bit = op)
    unsigned refused, missing;          // one that was asked for after it, and the operation that has to pass before that one
    bool running, spent, bad, lowering;
    bool serving;                       // for programs: no line per step, and only a shutdown ends it from outside
    const char *phase;
    struct iris_stop_at up, down;       // where the operation stopped, and the first trouble while powering down
    unsigned down_faults, down_passes;
    unsigned tcs_lost;                  // active TCS slots left alone after an uncertain command
    uint32_t address[IrisVotes];        // from the command database
    uint32_t level[2][16], levels[2];   // the levels behind an mxc.lvl and mmcx.lvl index
    uint32_t mxc_target, mmcx;          // our MMCX vote's index is only read
    uint32_t rsc_version, rsc_caps;
    struct iris_item_state item[IrisItems];
    bool ctl_on, core_on, hwmode, alive;        // still to be stopped, in this order from the right
    uint32_t pll_before[IRIS_PLL_WORDS], pll_run[IRIS_PLL_WORDS], pll_set, pll_back; unsigned pll_us;
    uint32_t dividers[2];               // of MVS0 and MVS0C, only read
    uint32_t look[IRIS_LOOK]; bool looked;
    uint32_t lpi[3];                    // last answers of the three bridges on the way down: 1, 1 and 0 are good
    unsigned slot[2], bank; bool parked, routed;
    uint32_t fault_status, fault_address, global_fault;
    uint32_t supported, scm_fails; int32_t scm_last;
    unsigned buffers; uint64_t mapped;  // most at a time, bytes
    char version[128];
    uint32_t boot_us, system_error;
    struct iris_decode decode;
    struct iris_empty empties[IRIS_EMPTIES];
    struct iris_check check;
    uint32_t unmaps, sync_us;           // TLB invalidations while serving, and the longest
    char log[IRIS_LOG]; unsigned log_used, log_lost;
};

// Runs one operation to its end, including the power-down. 0, or an errno value.
int iris_run(struct iris_state *c,unsigned op);
bool iris_op_known(unsigned op);
const char *iris_op_name(unsigned op);
size_t iris_summary(const struct iris_state *c,char *text,size_t size);
size_t iris_detail(const struct iris_state *c,char *text,size_t size);

// ---- For programs: the firmware stays up between streams (PongIrisServe.h). All of this from one thread, with nothing else at work. ----
int iris_serve_start(struct iris_state *c);                             // power, firmware, its first answer: about 0.1 s. 0 or an errno value
bool iris_serve_round(struct iris_state *c);                            // takes the firmware's messages. false: it is gone, call iris_serve_end
int iris_serve_end(struct iris_state *c);                               // closes what is open, everything off and looked at again
struct iris_kind {uint32_t codec, width, height; bool ten_bit;};        // of the visible picture
struct iris_picture {
    unsigned index;                     // to give it back
    uint64_t tag;                       // of the access unit it came from
    const uint8_t *luma, *chroma;       // of the visible picture: NV12, or P010
    uint32_t stride, width, height;
    bool ten_bit, broken;               // broken: the firmware says that something was missing
};
bool iris_kind_ok(const struct iris_kind *k);                           // sizes and formats that this block takes
// The most that a stream of this kind takes, as far as one can tell before its first picture. The same in `iris_stream_memory` for an
// open one, which knows better once a picture has come, and what is taken now by all.
uint64_t iris_kind_memory(const struct iris_kind *k);
uint64_t iris_stream_memory(unsigned id);
uint64_t iris_serve_memory(void);
void iris_serve_keep(uint64_t bytes);                                   // of IRIS_STREAM_MEMORY, for streams to come: no open one grows into it
// 0 and an id, EBUSY (all in use), ENOMEM, EINVAL, EIO (the firmware refused). A failure leaves nothing behind.
int iris_stream_open(struct iris_state *c,const struct iris_kind *k,unsigned *id);
bool iris_stream_close(struct iris_state *c,unsigned id);               // false: the firmware did not answer, it has to be stopped
// Ends this stream only: close it. The error is the firmware's, or one of these. Full: what it needs now is not there, and it would be
// the same again.
#define IRIS_STREAM_OURS 1u
#define IRIS_STREAM_FULL 2u
bool iris_stream_failed(unsigned id,uint32_t *error);
uint8_t *iris_stream_room(unsigned id,uint32_t *bytes);                 // a free buffer for an access unit, or NULL
bool iris_stream_feed(struct iris_state *c,unsigned id,uint32_t bytes,uint64_t tag);    // what was written to it
bool iris_stream_picture(struct iris_state *c,unsigned id,struct iris_picture *p);      // the next one, if there is one; it is held until
bool iris_stream_give(struct iris_state *c,unsigned id,unsigned index);                 // it is given back
unsigned iris_stream_pending(unsigned id);                              // pictures that came but were not taken yet
bool iris_stream_finish(struct iris_state *c,unsigned id);              // no more units for now: out with what is held back
bool iris_stream_finished(struct iris_state *c,unsigned id);            // that is done; the next unit has to be one that needs no other

// What the core needs from its surroundings: PongIris.cpp on the phone, test/model.c on the Mac.
int iris_hw_read(unsigned window,uint32_t offset,uint32_t *value);      // nonzero: the access faulted
int iris_hw_write(unsigned window,uint32_t offset,uint32_t value);
int iris_hw_read_wide(unsigned window,uint32_t offset,uint64_t *value);
int iris_hw_write_wide(unsigned window,uint32_t offset,uint64_t value);
void iris_hw_us(unsigned us);
void iris_hw_ms(unsigned ms);
uint64_t iris_hw_ns(void);
const char *iris_hw_stop(void);                                         // a reason to stop, or NULL
const char *iris_hw_leave(bool begin);                                  // the same for programs: a missing USB cable is none
bool iris_hw_lease(void);                                               // the voting slots, shared with Wi-Fi, the DSPs and the camera
void iris_hw_unlease(void);
bool iris_hw_route_lease(void);                                         // the SMMU's free groups and banks, shared with the same ones
void iris_hw_route_unlease(void);
unsigned iris_hw_route_skip(void);                                      // the group that the sound driver comes back to, or 0
void iris_hw_say(const char *phase,bool drain);                         // logged before the phase starts
bool iris_hw_open(void);
uint64_t iris_hw_memory_start(void);                                    // of the memory that macOS uses
// Zeroed memory in pages of 16 KiB, wired. Uncached: written and read past the cache, for the message queues. Block: only the block uses
// it, so it takes none of the kernel's addresses and has no pointer. The handle is NULL if there is none.
enum iris_memory {IrisMemoryCached, IrisMemoryUncached, IrisMemoryBlock};
void *iris_hw_memory(size_t bytes,enum iris_memory kind,void **handle);
uint64_t iris_hw_memory_page(void *handle,unsigned page);               // its physical address
void iris_hw_memory_free(void *handle);
void iris_hw_flush(const void *data,size_t bytes);                      // to memory, and out of the cache
uint32_t iris_hw_crc32(uint32_t crc,const void *data,size_t bytes);     // as in zlib
// Secure world: the calls that the video firmware needs and no others, with fixed arguments. 0, or nonzero for a refusal.
enum iris_scm {IrisScmSupported, IrisScmInit, IrisScmMemory, IrisScmStart, IrisScmStop, IrisScmProtect, IrisScms};
int iris_hw_scm(unsigned call,uint64_t metadata,int64_t *answer);
// The firmware's memory, only between IrisScmMemory and IrisScmStart.
bool iris_hw_carveout_open(void);
bool iris_hw_carveout_store(uint32_t offset,const uint8_t *data,uint32_t bytes);       // data NULL: zeros
void iris_hw_carveout_close(void);
#ifdef __cplusplus
}
#endif
