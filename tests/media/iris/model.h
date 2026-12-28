// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host model of what the video decoder's code touches. See model.c.
#pragma once
#include "PongIris.h"
struct plan {               // what goes wrong; all zero: nothing
    long fail_at;           // number of the register access that misbehaves, and how:
    enum {Fault=1, Dropped, Ones} fail_how;             // aborts, write has no effect (read as usual), read gives ~0
    int memory_at, scm_at, scm_how, route_lease_at, lease_at, store_at, stop_at;       // number of the call that fails
    bool gcc_off, cc_off, cc_mute, no_boot, silent, bad_init, no_lock, bridge_stuck, tcs_stuck, camera, taken_slot;
    int wrong_picture, stray_at, crash_at, second_change, packed, error_at, watchdog_at, lost_picture;     // picture number + 1
    int victim;             // the number of the session that these happen to, 0: all
    int pictures;           // that the firmware works with, if not what it takes for the clips on the phone: 6 for H.264, 7 for HEVC, 9 for VP9
    bool strict, deaf_close, by_display, many, sync_stuck;      // damage ends a session; no answer to a close; no output in the order of decoding
};
extern struct plan plan_now;
struct seen {               // what the model counted
    long steps; int memory, freed, live, scm, route_leases, leases, stores, says, mxc_votes, mm1_votes;
    unsigned violations;    // each would reset the phone, or break somebody else's block
    unsigned smmu_faults, opened, frames, sent, sessions, session_errors, changes, damaged, tlb, while_on, forgotten;
    uint64_t bytes, most_bytes, mapped, most_mapped;            // of memory, and of that what has an address in the kernel
    double mhz; int pll_words;          // values of PLL0 that differ from Linux' when it locks
    bool started_once;
};
extern struct seen seen;
void model_reset(void);                 // a freshly booted phone
bool model_is_off(const char **what);   // everything as after boot, apart from what is meant to stay up
void model_quiet(bool);
bool model_firmware(const char *path);  // reads the real image; false if it is not there
uint8_t *model_clip(unsigned codec,unsigned width,unsigned height,bool ten,unsigned frames,uint32_t *bytes);
unsigned model_order(unsigned i,unsigned frames);       // picture number of a clip's unit i
uint32_t model_unit(uint8_t *to,uint32_t bytes,unsigned codec,unsigned width,unsigned height,bool ten,unsigned frame);
uint32_t model_crc(unsigned width,unsigned height,bool ten,unsigned frame);
void model_row(uint8_t *to,uint32_t frame,uint32_t y,uint32_t width,bool ten,bool chroma);
unsigned model_sessions(void);          // open in the firmware now
