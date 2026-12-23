// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pong camera. Steps 0 and 1 (notes/camera1): look at what the camera needs, read the ultrawide sensor's chip ID once and
// put everything back. Steps 2 to 4 (notes/camera2): the receiver, one RAW10 frame in memory, then a stream.
// notes/camera4: the same steps for a second sensor, the IMX615 in the display. notes/camera5: and for a third, the IMX890, the main
// camera on the back. Only one of them has power at a time.
// Register facts come from the stock Cape device tree, from Linux 7.3 (camcc-sm8450.c, gdsc.c, clk-rcg2.c,
// clk-alpha-pll.c, i2c-qcom-cci.c, pinctrl-sm8450.c, rpmh-rsc.c, camss-csiphy-3ph-1-0.c, camss-csid-680.c,
// camss-vfe-680.c, s5kjn1.c, imx615.c, imx890.c, ak7375.c) and from Qualcomm's headers for this very block (cam_ife_csid_lite680.h, cam_vfe_lite68x.h).
// No code was taken from them.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#define CAM_ASSERT static_assert
#else
#define CAM_ASSERT _Static_assert
#endif

// kern.pong_camera_sensor. Everything that differs between them is in PongCameraPart.h.
enum cam_sensor {CamBack, CamFront, CamMain, CamSensors};       // S5KJN1, the ultrawide on the back; IMX615, in the display; IMX890, the main one

// Pins. GPIO 28-31 belong to TrustZone: even a read resets the phone. 36-39 are reserved by the stock tree, too.
// This list is the only way to a pin, and a forbidden number, or one that shares a mapped page with it, does not compile.
#define CAM_PIN_LIST_BACK(X) X(CamPinMclk,102) X(CamPinSda,114) X(CamPinScl,115) X(CamPinReset,117)
#define CAM_PIN_LIST_FRONT(X) X(CamPinFrontMclk,105) X(CamPinFrontSda,110) X(CamPinFrontScl,111) X(CamPinFrontReset,118)
#define CAM_PIN_LIST_MAIN(X) X(CamPinMainMclk,101) X(CamPinMainSda,112) X(CamPinMainScl,113) X(CamPinMainReset,24)
#define CAM_PIN_LIST(X) CAM_PIN_LIST_BACK(X) CAM_PIN_LIST_FRONT(X) CAM_PIN_LIST_MAIN(X)
enum cam_pin {
#define X(name,number) name=number,
    CAM_PIN_LIST(X)
#undef X
};
#define CAM_TLMM 0x0f100000ull
#define CAM_PAGE 0x4000ull
#define CAM_PIN_PAGE(n) ((CAM_TLMM+0x1000ull*(n))&~(CAM_PAGE-1))
#define CAM_PIN_CLEAR(n,first,last) ((n)<(first) || (n)>(last))
#define CAM_PAGE_CLEAR(n,first,last) (CAM_PIN_PAGE(n)+CAM_PAGE<=CAM_TLMM+0x1000ull*(first) || CAM_PIN_PAGE(n)>=CAM_TLMM+0x1000ull*((last)+1))
#define X(name,number) \
    CAM_ASSERT(CAM_PIN_CLEAR(number,28,31) && CAM_PIN_CLEAR(number,36,39),"this pin is not ours"); \
    CAM_ASSERT(CAM_PAGE_CLEAR(number,28,31) && CAM_PAGE_CLEAR(number,36,39),"this pin's page also holds a forbidden pin");
CAM_PIN_LIST(X)
#undef X

// Register blocks. Offsets are from these bases, and only the pages listed in cam_pages are ever mapped.
// CamPhy is CSIPHY2, CamCsid the first small receiver (CSID-lite0), CamIfe its write engine (IFE-lite0), CamSmmu the apps SMMU.
// CamCci is CCI1. CCI0 has two buses, the front camera's and the main camera's. CSIPHY5 is the front's, CSIPHY1 the main one's.
// Receiver, write engine and SMMU window serve all of them.
enum cam_window {CamGcc, CamCc, CamCci, CamTlmm, CamRsc, CamDb, CamPhy, CamCsid, CamIfe, CamSmmu, CamCci0, CamPhy5, CamPhy1, CamWindows};
struct cam_page {uint8_t window; uint64_t pa; uint32_t bytes;};
extern const uint64_t cam_base[CamWindows];
extern const char *const cam_window_name[CamWindows];
#define CAM_PAGES 19
extern const struct cam_page cam_pages[CAM_PAGES];
// The complete list of registers this code can touch. Checked before every access, here (for the running sensor alone, so that
// one never touches what is only the other's) and again next to the hardware.
bool cam_allowed(unsigned window,uint32_t offset,bool write);
// The two table base registers of our own context, the only 64-bit accesses.
bool cam_allowed_wide(unsigned window,uint32_t offset);

// Look to Ring are the new ones. Each adds one kind of access and is refused until the ones before it passed in this boot.
enum cam_op {CamOpBus=1, CamOpClocks, CamOpVotes, CamOpIdLinux, CamOpIdStock,
    CamOpLook, CamOpPll, CamOpStream, CamOpFrame, CamOpRing, CamOps};

// ---- The picture: RAW10, four pixels in five bytes, every line padded to 16 bytes ----
// Back 2032x1536, front 3280x2464, main 4096x3072. The lines of the front and the main sensor begin B G, G R; readers know G R and
// G B. So the picture that is handed out begins at their second line, G R, and has two lines less: the same format for all cameras.
struct cam_shape {
    uint32_t width, height, line, stride, frame;            // what the sensor sends; bytes of a line, with padding, of all lines
    uint32_t pieces, pages;                                 // the frame in pieces of 4 KiB and in pages of the processor
    uint32_t step, tables;                                  // distance of the frames in the engine's space, tables of level 3 for each
    uint32_t skip, shown, bayer;                            // lines left out at the top, lines handed out, order of the first two pixels
};
struct cam_shape cam_shape(unsigned sensor);
#define CAM_CPU_PAGE 16384u
#define CAM_LEAF 4096u
#define CAM_MOST_PAGES 960u             // of the largest frame
#define CAM_SLOTS 4u
// Where the write engine sees the frames: 8 or 16 MiB apart, 3.7, 9.7 or 15 MiB of each mapped. Every other address in its space faults.
#define CAM_IOVA 0x10000000u
// Page tables: level 1, level 2, and two (back), five (front) or eight (main) of level 3 for each frame, 4 KiB each.
// The main camera has a block of its own, so that the other two need no larger one than before.
#define CAM_TABLES(sensor) (2u+((sensor)==CamMain ? 8u : 5u)*CAM_SLOTS)
#define CAM_TABLE_MEMORY(sensor) ((CAM_TABLES(sensor)*CAM_LEAF+CAM_CPU_PAGE-1)&~(CAM_CPU_PAGE-1))
// The global SMMU state that all drivers of this port expect (PongSmmu.h). Checked against it in PongCamera.cpp.
#define CAM_SMMU_CR0 0x200406u
#define CAM_SMMU_CR0_MASK (~(0xfu<<16))

// Settings, a set for each sensor. They take effect with the next operation, exposure and gain also while a stream runs.
// Pattern: 0 the real picture, 1 one colour, 2 colour bars, 3 fading bars, 4 noise. Frames: length of a stream, 0 is until
// stopped. ByFrame: the write engine counts frames instead of lines. Settle: wait of the receiver's lanes, in 2.5 ns.
// Exposure is in lines (back 8 us, front 4.37 us, main 8.71 us), gain in 1/32 for all, whatever the sensor's own number for it is.
// Focus: 0 leaves the main camera's focus motor without power (default). 1 to 4095 is a position; the others have no motor here.
enum cam_option {CamPattern, CamExposure, CamGain, CamFrames, CamByFrame, CamSettle, CamFocus, CamOptions};
struct cam_choice {const char *name; uint32_t low,high,normal;};
struct cam_choice cam_choice(unsigned sensor,unsigned option);
bool cam_set(unsigned sensor,unsigned option,uint32_t value);
uint32_t cam_get(unsigned sensor,unsigned option);
void cam_stop_stream(void);             // ends a running stream after its current frame, from any thread

// Everything a power-up can change, in the order in which it is shown: what it is for, its name with the back, the front and the main camera.
#define CAM_ITEM_LIST(X) \
    CAM_ITEM_SAME(X,Mxc,"mxc.lvl vote") CAM_ITEM_SAME(X,GccAxi,"gcc_camera_hf_axi") CAM_ITEM_SAME(X,GdscClk,"cam_cc_gdsc_clk") \
    CAM_ITEM_SAME(X,Titan,"TITAN_TOP") CAM_ITEM_SAME(X,Pll0,"PLL0") X(Phy,"csiphy2","csiphy5","csiphy1") CAM_ITEM_SAME(X,Csid,"csid-lite0") \
    CAM_ITEM_SAME(X,Engine,"write engine") CAM_ITEM_SAME(X,Route,"smmu route") \
    CAM_ITEM_SAME(X,RcgAhb,"rcg slow_ahb") CAM_ITEM_SAME(X,RcgNoc,"rcg camnoc_axi") X(RcgCci,"rcg cci_1","rcg cci_0","rcg cci_0") \
    X(RcgMclk,"rcg mclk2","rcg mclk5","rcg mclk1") CAM_ITEM_SAME(X,RcgRx,"rcg cphy_rx") X(RcgTimer,"rcg csi2phytimer","rcg csi5phytimer","rcg csi1phytimer") \
    CAM_ITEM_SAME(X,RcgLite,"rcg ife_lite") CAM_ITEM_SAME(X,RcgCsid,"rcg ife_lite_csid") \
    CAM_ITEM_SAME(X,ClkNoc,"clk camnoc_axi") CAM_ITEM_SAME(X,ClkAhb,"clk cpas_ahb") X(ClkCci,"clk cci_1","clk cci_0","clk cci_0") \
    X(ClkMclk,"clk mclk2","clk mclk5","clk mclk1") CAM_ITEM_SAME(X,ClkLiteAhb,"clk ife_lite_ahb") CAM_ITEM_SAME(X,ClkCpasLite,"clk cpas_ife_lite") \
    CAM_ITEM_SAME(X,ClkLite,"clk ife_lite") CAM_ITEM_SAME(X,ClkCsid,"clk lite_csid") CAM_ITEM_SAME(X,ClkRx,"clk lite_cphy_rx") \
    X(ClkPhy,"clk csiphy2","clk csiphy5","clk csiphy1") X(ClkTimer,"clk csi2phytimer","clk csi5phytimer","clk csi1phytimer") \
    X(RailCore,"rail ldoi2","rail ldoj1","rail ldoi1") X(RailAnalog,"rail ldoi6","rail ldoi3","rail ldoj5") CAM_ITEM_SAME(X,RailIo,"rail ldoj3") \
    X(RailCustom,"no rail","no rail","rail ldoi5") X(RailFocus,"no rail","no rail","rail ldoi7") \
    X(PinMclk,"GPIO102","GPIO105","GPIO101") X(PinSda,"GPIO114","GPIO110","GPIO112") X(PinScl,"GPIO115","GPIO111","GPIO113") \
    X(PinReset,"GPIO117","GPIO118","GPIO24")
#define CAM_ITEM_SAME(X,name,text) X(name,text,text,text)
enum cam_item {
#define X(name,back,front,main) CamItem##name,
    CAM_ITEM_LIST(X)
#undef X
    CamItems
};
// Raised: the MXC vote, which stays up until reboot on purpose. Lost: not known to be back, no more power-ups this boot.
enum cam_end {CamUntouched, CamRestored, CamRaised, CamLost};
struct cam_item_state {bool known, touched; uint8_t end; uint32_t before[3], now[3];};
struct cam_stop {const char *phase, *why; uint8_t window; uint32_t reg, got, want;};

// ---- What the picture path found. Counters are only ever written by the thread that runs the operation. ----
#define CAM_PLL_WORDS 15
#define CAM_LOOK 46
struct cam_pipe {
    uint32_t pll_before[CAM_PLL_WORDS], pll_run[CAM_PLL_WORDS];         // words of PLL0, off and running
    uint32_t pll_set, pll_back;                                         // words that read back differently, bit = word
    unsigned pll_us;                                                    // time to lock
    uint32_t look[CAM_LOOK]; bool looked;
    uint32_t csid_version, ife_version, phy_version;
    bool by_frame, rx_on, phy_on, rdi_on, engine_on, stream_on;                   // still to be stopped
    unsigned sensor_writes; uint32_t sensor_size[2], sensor_frame[2], sensor_order;
    uint32_t packets, ecc, crc, rx_irq, long_packet, short_packet, phy_status[11];
    uint32_t cphy_header, capture, trio[6];                             // main camera only: its lanes have three wires
    unsigned window_ms;                                                 // over which the packets were counted
    // memory
    uint64_t tables;
    unsigned bank, slot; bool parked;
    uint32_t fault_status, fault_address, global_fault; unsigned faults;
    uint32_t buf_done, rdi_irq, violation[3], engine_at; unsigned no_done;
    unsigned leaves, same_rows, mean[4];                                // of the last frame, see measure()
    uint32_t frames, reused, partial;                                   // finished; not kept because all slots were in use; with holes
    uint64_t first_ns, last_ns;
};
// The finished frames. `latest` is a slot number plus one, `held` counts readers of a slot.
struct cam_frame {uint32_t sequence, exposure, gain, pattern, leaves, by_frame, apart; uint64_t ns;};     // apart: bytes from line to line
struct cam_ring {uint32_t latest, sequence, held[CAM_SLOTS]; struct cam_frame frame[CAM_SLOTS];};
struct cam_frame_header {
    uint32_t magic, bytes, width, height, stride, bayer;                    // bayer: the first two pixels are 0 GR, 1 GB
    uint32_t frame_bytes, sequence, exposure, gain, pattern, leaves, by_frame, sensor;
    uint64_t ns;
};
CAM_ASSERT(sizeof(struct cam_frame_header)==64,"tools/camera_png.py reads this");
#define CAM_MAGIC 0x314d4143u           // "CAM1"
// Takes the newest finished frame, also while a stream runs. The slot stays untouched until it is let go.
bool cam_frame_hold(unsigned sensor,unsigned *slot,struct cam_frame_header *header);
const void *cam_frame_data(unsigned sensor,unsigned slot);          // of a slot that is held: frame_bytes from here on
void cam_frame_release(unsigned sensor,unsigned slot);
uint32_t cam_frames_done(unsigned sensor);
bool cam_locked(void);                  // one of the sensors left something behind: neither runs again before a reboot

// The rails by what they are for. Back: ldoi2, ldoi6, ldoj3. Front: ldoj1, ldoi3, ldoj3. Main: ldoi1, ldoj5, ldoj3, ldoi5, ldoi7.
// The last two are only the main camera's: a second supply of the sensor, and the focus motor's.
enum cam_vote {CamVoteMxc, CamVoteMmcx, CamVoteCore, CamVoteAnalog, CamVoteIo, CamVoteCustom, CamVoteFocus, CamVotes};
struct cam_state {
    unsigned sensor;                // set once, before the first operation
    struct cam_shape shape;         // of the last operation
    unsigned op, passed;            // last operation, surveys passed since boot (bit = op)
    bool running, spent, bad, lowering;
    const char *phase;
    struct cam_stop up, down;       // where the operation stopped, and the first trouble while powering down
    unsigned down_faults, down_passes;
    unsigned tcs_lost;              // active TCS slots left alone after an uncertain command
    uint32_t address[CamVotes];     // from the command database
    uint32_t level[2][16];          // the levels behind an mxc.lvl and mmcx.lvl index
    uint32_t levels[2], mxc_target;
    uint32_t mmcx;                  // our vote's index, read only
    uint32_t gcc_ahb, gcc_xo, rsc_version, rsc_caps;
    struct cam_item_state item[CamItems];
    bool cci_open, id_read;
    uint32_t focus;                 // where the motor was sent in this operation, 0: it has no power
    bool motor;                     // the I2C transfer that runs is for the motor, not for the sensor
    uint32_t cci_version, cci_status, bus, id;
    struct cam_pipe pipe;
};

// Runs one operation to its end, including the power-down. 0, or an errno value.
int cam_run(struct cam_state *c,unsigned op);
bool cam_op_known(unsigned op);
const char *cam_op_name(unsigned op);
const char *cam_who(unsigned sensor);       // "", "FRONT " or "MAIN ", the first word of a status
size_t cam_summary(const struct cam_state *c,char *text,size_t size);
size_t cam_detail(const struct cam_state *c,char *text,size_t size);

// What the core needs from its surroundings: PongCamera.cpp on the phone, test/model.c on the Mac.
int cam_hw_read(unsigned window,uint32_t offset,uint32_t *value);   // nonzero: the access faulted
int cam_hw_write(unsigned window,uint32_t offset,uint32_t value);
void cam_hw_us(unsigned us);
void cam_hw_ms(unsigned ms);
const char *cam_hw_stop(void);                                      // a reason to stop, or NULL
bool cam_hw_lease(void);                                            // the voting slots, shared with Wi-Fi and the DSPs
void cam_hw_unlease(void);
void cam_hw_say(const char *phase,bool drain);                      // logged before the phase starts
bool cam_hw_open(void);
// The picture path only.
int cam_hw_read_wide(unsigned window,uint32_t offset,uint64_t *value);
int cam_hw_write_wide(unsigned window,uint32_t offset,uint64_t value);
bool cam_hw_route_lease(void);                                      // the SMMU's free groups and banks, shared with sound, Wi-Fi and the DSP
void cam_hw_route_unlease(void);
unsigned cam_hw_route_skip(void);                                   // the group that the sound driver comes back to, or 0
bool cam_hw_reserve(unsigned sensor,unsigned slots);                // memory for the tables and this many frames, kept until reboot
void *cam_hw_frame(unsigned sensor,unsigned slot);
uint64_t cam_hw_frame_page(unsigned sensor,unsigned slot,unsigned page);    // physical address of one 16 KiB page, 0 if there is none
uint64_t *cam_hw_tables(unsigned sensor,uint64_t *physical);
void cam_hw_flush(const void *data,size_t bytes);                   // to memory, and out of the cache
void cam_hw_flush_each(const void *data,size_t bytes,size_t step);  // the same for the one line of cache at the start of each step
uint64_t cam_hw_ns(void);
#ifdef __cplusplus
}
#endif
