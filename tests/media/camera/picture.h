    // The picture path's part of struct model (test/picture.c).
    uint32_t pll[CAM_PLL_WORDS]; uint64_t pll_at;
    uint32_t phy[3][0x500], csid[0x180], ife[0x140];
    struct {uint16_t reg,value; unsigned us;} lane_log[256]; unsigned lane_writes; uint64_t lane_at, trios_at;       // of the main camera's lanes
    bool reset_done; uint32_t seen_rx, seen_rdi, seen_rdi1, seen_wm[3];       // as set when a frame was written
    uint16_t sensor[0x1000]; uint8_t front[0x10000],front_last[0x10000]; unsigned front_writes,last_gain,last_exposure; bool streaming; uint64_t stream_at, power_wait; unsigned step, indirect;
    // frames: number k begins at stream_at+k*Period, its last line comes at +Active
    uint64_t begun, ended; bool writing; uint32_t armed, active, next_address; bool has_next;
    unsigned engine_frames, dropped;
    uint32_t rx_events, done_events, path_events;
    uint32_t smr[113], s2cr[113], cbar[128], cba2r[128], sctlr[128], fsr[128], far[128], tcr[128], tcr2[128], mair[128][2]; uint64_t ttbr[128][2];
    uint32_t cr0, gfsr; bool route_leased, tlb_asked, tlb_synced; unsigned tlb_busy; unsigned our_bank;
