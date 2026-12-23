// SPDX-License-Identifier: BSD-2-Clause-Patent AND GPL-2.0-only
// GPL-2.0-only: the tables of the CSIPHY, from Linux' camss-csiphy-3ph-1-0.c.
// Copyright (c) 2011-2015, The Linux Foundation. All rights reserved. Copyright (C) 2016-2018 Linaro Ltd.
// Included by PongCameraCore.c. The way of a picture: sensor, CSIPHY2, 5 or 1, CSID-lite0, write engine, memory; and PLL0, which clocks it.

// ---- Settings, from any thread ----
static uint32_t chosen[CamSensors][CamOptions]={{2,0x100,0xc0,300,0,30,0},{2,2290,0x80,300,0,29,0},{2,1148,0x80,300,0,28,0}};     // cam_choice().normal
static uint32_t stream_stop;
bool cam_set(unsigned sensor,unsigned option,uint32_t value)
{
    if (sensor>=CamSensors || option>=CamOptions) return false;
    const struct cam_choice k=cam_choice(sensor,option);
    if (value<k.low || value>k.high) return false;
    __atomic_store_n(&chosen[sensor][option],value,__ATOMIC_RELAXED);
    return true;
}
uint32_t cam_get(unsigned sensor,unsigned option)
{
    return sensor<CamSensors && option<CamOptions ? __atomic_load_n(&chosen[sensor][option],__ATOMIC_RELAXED) : 0;
}
void cam_stop_stream(void) {__atomic_store_n(&stream_stop,1,__ATOMIC_RELEASE);}

// ---- PLL0, Lucid OLE. Its settings are those of Linux for SM8475: 1200 MHz, half of it on "even", a third on "odd". ----
static const struct {uint8_t reg; uint32_t value;} pll_values[]={
    {PllL,0x4444003e},{PllAlpha,0x8000},{PllConfig,0x20485699},{PllConfigU,0x00182261},{PllConfigU1,0x82aa299c},
    {PllUser,0x8400},{PllUserU,5},{PllTest,0},{PllTestU,3},{PllTestU1,0x9000},{PllTestU2,0x34}};
#define PLL_OUT 1u                  // MODE: outputs, reset released, locked
#define PLL_RESET_N 4u
#define PLL_LOCKED (1u<<31)
#define PLL_OUTPUTS 7u              // USER: main, even, odd
#define PLL_VOTED (1u<<25)          // USER: run by votes instead of by these registers
#define CFG_PARENT 0x700u
static void pll_look(struct cam_state *c,bool first)
{
    keep(c,CamItemPll0,first,0,rd(c,CamCc,PllMode));
    keep(c,CamItemPll0,first,1,rd(c,CamCc,PllOpmode));
    keep(c,CamItemPll0,first,2,rd(c,CamCc,PllUser));
}
static void pll_words(struct cam_state *c,uint32_t *to) {for (unsigned i=0;i<CAM_PLL_WORDS;i++) to[i]=rd(c,CamCc,4*i);}
static bool survey_pipe(struct cam_state *c)
{
    if (!phase(c,"pll0",true) || !gate(c)) return false;
    pll_words(c,c->pipe.pll_before);
    pll_look(c,true);
    const uint32_t *b=c->item[CamItemPll0].before;
    if (c->bad) return false;
    if (b[0]==~0u || (b[0]&(PLL_OUT|PLL_LOCKED)) || (b[1]&7) || (b[2]&PLL_VOTED)) return stop(c,"PLL0 is not off",CamCc,PllMode,b[0],0);
    c->item[CamItemPll0].known=true;
    return phase(c,"picture-clocks",true) && survey_clock_set(c,true);
}
static bool pll_on(struct cam_state *c)
{
    struct cam_pipe *p=&c->pipe;
    if (!phase(c,"pll0-on",true)) return false;
    c->item[CamItemPll0].touched=true;
    for (unsigned i=0;i<COUNT(pll_values);i++) wr(c,CamCc,pll_values[i].reg,pll_values[i].value);
    p->pll_set=0;                   // only noted: the lock decides
    for (unsigned i=0;i<COUNT(pll_values);i++) if (rd(c,CamCc,pll_values[i].reg)!=pll_values[i].value) p->pll_set|=1u<<pll_values[i].reg/4;
    wr(c,CamCc,PllMode,rd(c,CamCc,PllMode)&~PLL_OUT);
    wr(c,CamCc,PllOpmode,0);
    wr(c,CamCc,PllMode,rd(c,CamCc,PllMode)|PLL_RESET_N);
    wr(c,CamCc,PllOpmode,1);
    p->pll_us=0;
    while (!c->bad && !(rd(c,CamCc,PllMode)&PLL_LOCKED)) {
        if (p->pll_us>=2000) {pll_words(c,p->pll_run);return stop(c,"PLL0 did not lock",CamCc,PllMode,p->pll_run[0],PLL_LOCKED);}
        cam_hw_us(2);
        p->pll_us+=2;
    }
    wr(c,CamCc,PllUser,rd(c,CamCc,PllUser)|PLL_OUTPUTS);
    wr(c,CamCc,PllMode,rd(c,CamCc,PllMode)|PLL_OUT);
    poll(c,CamCc,PllMode,PLL_LOCKED|PLL_RESET_N|PLL_OUT,PLL_LOCKED|PLL_RESET_N|PLL_OUT,0,"PLL0 did not stay locked");
    pll_words(c,p->pll_run);
    pll_look(c,false);
    return !c->bad;
}
static bool pll_off(struct cam_state *c)
{
    struct cam_pipe *p=&c->pipe;
    for (unsigned i=0;i<RcgCount;i++) {
        // A new setting that was written but never loaded counts as the old one.
        const uint32_t cfg=rd(c,CamCc,rcg_reg(c,i)+4),cmd=rd(c,CamCc,rcg_reg(c,i));
        if (c->bad || (cfg&CFG_PARENT) || (cmd&RCG_BUSY)) return stop(c,"a clock still runs from PLL0, it stays on",CamCc,rcg_reg(c,i)+4,cfg,cmd);
    }
    wr(c,CamCc,PllMode,rd(c,CamCc,PllMode)&~PLL_OUT);
    wr(c,CamCc,PllUser,rd(c,CamCc,PllUser)&~PLL_OUTPUTS);
    wr(c,CamCc,PllOpmode,0);
    // It is in standby now, so its other words can go back as well. A word that will not is only noted.
    for (unsigned i=PllL/4;i<CAM_PLL_WORDS;i++) wr(c,CamCc,4*i,p->pll_before[i]);
    wr(c,CamCc,PllMode,(rd(c,CamCc,PllMode)&~PLL_RESET_N)|(p->pll_before[0]&PLL_RESET_N));
    p->pll_back=0;
    for (unsigned i=PllL/4;i<CAM_PLL_WORDS;i++) if (rd(c,CamCc,4*i)!=p->pll_before[i]) p->pll_back|=1u<<i;
    return !c->bad;
}
// All clocks of the picture path; from the crystal, or at 400 MHz from PLL0.
static bool picture_clocks(struct cam_state *c,bool fast)
{
    if (!phase(c,fast ? "picture-clocks-400" : "picture-clocks-on",true)) return false;
    for (unsigned i=BaseRcgs;i<RcgCount;i++) if (!rcg_on(c,i,fast ? rcg_fast(c,i) : 0)) return false;
    for (unsigned i=BaseClocks;i<ClkCount;i++) if (!clock_on(c,i)) return false;
    return true;
}

// ---- Look at the three blocks. Nothing is written. ----
#define LOOK_LIST(X) \
    X(CamPhy,0x1000,"ctrl0") X(CamPhy,0x1014,"ctrl5") X(CamPhy,0x1018,"ctrl6") X(CamPhy,0x101c,"ctrl7") \
    X(CamPhy,0x10b0,"st0") X(CamPhy,0x10b4,"st1") X(CamPhy,0x10b8,"st2") X(CamPhy,0x10bc,"st3") X(CamPhy,0x10c0,"st4") X(CamPhy,0x10c4,"st5") \
    X(CamCsid,0x000,"version") X(CamCsid,0x00c,"reset-cfg") X(CamCsid,0x07c,"top-irq") X(CamCsid,0x080,"top-mask") X(CamCsid,0x08c,"done-irq") \
    X(CamCsid,0x09c,"rx-irq") X(CamCsid,0x0a0,"rx-mask") X(CamCsid,0x0ec,"rdi0-irq") X(CamCsid,0x200,"rx-cfg0") X(CamCsid,0x204,"rx-cfg1") \
    X(CamCsid,0x208,"capture") X(CamCsid,0x240,"packets") X(CamCsid,0x244,"ecc") X(CamCsid,0x248,"crc") X(CamCsid,0x500,"rdi0-cfg0") \
    X(CamCsid,0x504,"rdi0-ctrl") X(CamCsid,0x510,"rdi0-cfg1") \
    X(CamIfe,0x000,"version") X(CamIfe,0x01c,"top-irq0") X(CamIfe,0x020,"top-irq1") X(CamIfe,0x024,"top-mask0") X(CamIfe,0x028,"top-mask1") \
    X(CamIfe,0x218,"bus-mask0") X(CamIfe,0x21c,"bus-mask1") X(CamIfe,0x228,"bus-irq0") X(CamIfe,0x22c,"bus-irq1") X(CamIfe,0x264,"violation") \
    X(CamIfe,0x268,"overflow") X(CamIfe,0x270,"image") X(CamIfe,0x400,"wm0-cfg") X(CamIfe,0x404,"wm0-addr") X(CamIfe,0x40c,"wm0-cfg0") \
    X(CamIfe,0x410,"wm0-cfg1") X(CamIfe,0x414,"wm0-cfg2") X(CamIfe,0x460,"wm0-prefetch") X(CamIfe,0x470,"wm0-at")
static const struct {uint8_t window; uint16_t reg; const char *name;} looks[]={
#define X(window,reg,name) {window,reg,name},
    LOOK_LIST(X)
#undef X
};
CAM_ASSERT(COUNT(looks)==CAM_LOOK,"room for the look");
static unsigned look_window(const struct cam_state *c,unsigned i) {return looks[i].window==CamPhy ? phy(c) : looks[i].window;}
static bool versions(struct cam_state *c)
{
    struct cam_pipe *p=&c->pipe;
    p->csid_version=rd(c,CamCsid,CsidVersion);
    p->ife_version=rd(c,CamIfe,IfeVersion);
    if (c->bad) return false;
    // The lite receiver counts for itself: 3.0.0 on this chip (measured 2026-12-22). No source names it; 6.8.0 is the full receiver.
    if (p->csid_version!=0x30000000) return stop(c,"not the receiver we know",CamCsid,CsidVersion,p->csid_version,0x30000000);
    if (!p->ife_version || p->ife_version==~0u) return stop(c,"write engine does not answer",CamIfe,IfeVersion,p->ife_version,0);
    return true;
}
static bool look(struct cam_state *c)
{
    unsigned window=CamWindows;
    c->pipe.looked=false;
    for (unsigned i=0;i<CAM_LOOK;i++) {
        if (looks[i].window!=window) {
            window=looks[i].window;
            if (!phase(c,window==CamPhy ? phy_text(c,PhyLook) : window==CamCsid ? "look-csid-lite0" : "look-write-engine",true)) return false;
        }
        c->pipe.look[i]=rd(c,look_window(c,i),looks[i].reg);
    }
    c->pipe.looked=!c->bad;
    return versions(c) && phase(c,"look-smmu",true) && route(c,route_look);
}

// ---- The sensor. Every write is one I2C transfer of about a millisecond. ----
static bool sensor_write(struct cam_state *c,uint16_t reg,uint32_t v,unsigned bytes)
{
    if (bytes==1) v<<=8;                                // the first byte is the only one
    const uint32_t w[]={1u|slave(c)<<4, 9u|(2+bytes)<<4|(uint32_t)(reg>>8)<<8|(uint32_t)(reg&255)<<16|(v>>8&255)<<24, v&255, 8u|1u<<8};
    if (bytes==1) {
        const uint32_t one[]={w[0],w[1],w[3]};
        cci_queue(c,0,one,COUNT(one),CCI_WRITTEN);
    } else cci_queue(c,0,w,COUNT(w),CCI_WRITTEN);
    c->pipe.sensor_writes+=!c->bad;
    return !c->bad;
}
static bool sensor_table(struct cam_state *c,const struct cam_sensor_write *t,unsigned n)
{
    for (unsigned i=0;i<n && !c->bad;i++) {
        const char *why=i%64 ? NULL : cam_hw_stop();
        if (why) return stop(c,why,CamWindows,0,i,n);
        sensor_write(c,t[i].reg,t[i].value,2);
    }
    return !c->bad;
}
static bool sensor_bytes(struct cam_state *c,const struct cam_sensor_byte *t,unsigned n)     // the same for registers of one byte
{
    for (unsigned i=0;i<n && !c->bad;i++) {
        const char *why=i%64 ? NULL : cam_hw_stop();
        if (why) return stop(c,why,CamWindows,0,i,n);
        sensor_write(c,t[i].reg,t[i].value,1);
    }
    return !c->bad;
}
// ---- The focus motor of the main camera, AK7377, in the way of Linux' ak7375.c. Only if a position is asked for before the start. ----
static bool motor_write(struct cam_state *c,uint32_t reg,uint32_t v,unsigned bytes)     // registers of one byte
{
    if (bytes==1) v<<=8;
    const uint32_t w[]={1u|MOTOR<<4, 9u|(1+bytes)<<4|reg<<8|(v>>8&255)<<16|(v&255)<<24, 8u|1u<<8};
    c->motor=true;
    cci_queue(c,0,w,COUNT(w),CCI_WRITTEN);
    c->motor=false;
    return !c->bad;
}
static bool motor_go(struct cam_state *c,uint32_t position) {return motor_write(c,0,position<<4,2);}
static bool focus_on(struct cam_state *c)
{
    const uint32_t to=cam_get(c->sensor,CamFocus);
    if (!to || c->bad) return !c->bad;
    if (!phase(c,"focus-motor",true) || !rail_on(c,RailFocus,true)) return false;
    cam_hw_ms(40);                                      // Linux waits 10 and tries again; this phone's motor answered after 20
    if (!phase(c,"focus-move",false) || !motor_write(c,2,0,1)) return false;       // awake
    for (uint32_t at=to%64;at<=to;at+=64) {             // in small steps, so that the lens does not knock
        if (!motor_go(c,at)) return false;
        cam_hw_ms(1);
    }
    c->focus=to;
    return true;
}
static void focus_off(struct cam_state *c)              // the same way back to 0, then asleep
{
    if (!c->focus || !c->cci_open) return;
    phase(c,"focus-back",false);
    for (uint32_t at=c->focus&~63u;motor_go(c,at) && at;at-=64) cam_hw_ms(1);
    motor_write(c,2,0x40,1);
    settle(c);
}

struct cam_shot {uint32_t pattern,exposure,gain;};
static struct cam_shot shot_now(const struct cam_state *c)
{
    return (struct cam_shot){cam_get(c->sensor,CamPattern),cam_get(c->sensor,CamExposure),cam_get(c->sensor,CamGain)};
}
// Writes what changed.
static bool sensor_shot(struct cam_state *c,struct cam_shot *is,struct cam_shot want,bool all)
{
    if (all || want.exposure!=is->exposure) sensor_write(c,0x0202,want.exposure,2);
    if (all || want.gain!=is->gain) sensor_write(c,0x0204,gain_code(c,want.gain),2);
    if (all || want.pattern!=is->pattern) sensor_write(c,0x0600,want.pattern,2);
    *is=want;
    const uint32_t focus=c->focus ? cam_get(c->sensor,CamFocus) : 0;
    if (focus && focus!=c->focus && motor_go(c,focus)) c->focus=focus;     // a motor without power stays so until the next start
    return !c->bad;
}
static void sensor_note(struct cam_state *c)            // only noted. What really arrives is measured in the receiver
{
    c->pipe.sensor_size[0]=sensor_read(c,0x034c);
    c->pipe.sensor_size[1]=sensor_read(c,0x034e);
    c->pipe.sensor_order=sensor_read(c,0x0006)>>8;
}
// IMX615, IMX890: common part, mode, exposure, all as in imx615.c and imx890.c. No waits in between, there or in the stock files.
static bool sony_setup(struct cam_state *c,struct cam_shot *shot)
{
    if (!phase(c,"sensor-setup",false)) return false;
    if (is_main(c)) {if (!sensor_bytes(c,main_init,COUNT(main_init)) || !sensor_bytes(c,main_mode,COUNT(main_mode))) return false;}
    else if (!sensor_bytes(c,front_init,COUNT(front_init)) || !sensor_bytes(c,front_mode,COUNT(front_mode))) return false;
    sensor_write(c,0x0101,3,1);                         // turned by 180 degrees, not mirrored: the first pixels are B G
    if (!sensor_shot(c,shot,shot_now(c),true)) return false;
    sensor_note(c);
    return !c->bad;
}
static bool sensor_setup(struct cam_state *c,struct cam_shot *shot)
{
    if (is_front(c) || is_main(c)) return sony_setup(c,shot);
    static const struct cam_sensor_write start[]={{0x6028,0x4000},{0x0000,0x0001},{0x0000,0x38e1},{0x001e,0x0007},{0x6028,0x4000},{0x6010,0x0001}};
    if (!phase(c,"sensor-setup",false) || !sensor_table(c,start,COUNT(start))) return false;
    cam_hw_ms(5);
    sensor_write(c,0x6226,0x0001,2);
    cam_hw_ms(10);
    // Common part, then the rest of the set that Linux uses for a 19.2 MHz clock, then the mode.
    if (!sensor_table(c,sensor_init,COUNT(sensor_init)) || !sensor_write(c,0x6028,0x4000,2) || !sensor_write(c,0x0106,1,1)) return false;
    static const struct cam_sensor_write tail[]={{0x0bcc,0x0000},{0x6028,0x2400},{0x602a,0x2174},{0x6f12,0x0400}};
    if (!sensor_table(c,tail,COUNT(tail)) || !sensor_table(c,sensor_mode,COUNT(sensor_mode)) || !sensor_shot(c,shot,shot_now(c),true)) return false;
    sensor_write(c,0x0101,3,1);                         // turned by 180 degrees, as Linux has it: the first pixels are G B
    sensor_note(c);
    return !c->bad;
}

// ---- CSID-lite0: reset, all lanes in order from the sensor's CSIPHY, everything counted, no path open ----
static bool csid_reset(struct cam_state *c)
{
    wr(c,CamCsid,CsidResetCfg,1u<<4|1u);                // at once, the write engine with it
    wr(c,CamCsid,CsidTopMask,1);
    wr(c,CamCsid,CsidResetCmd,2);                       // the function, not the registers
    poll(c,CamCsid,CsidTopIrq,1,1,10000,"receiver reset did not finish");
    wr(c,CamCsid,CsidTopClear,~0u);
    wr(c,CamCsid,CsidIrqCmd,1);
    return !c->bad;
}
static bool receiver_on(struct cam_state *c)
{
    if (!phase(c,"receiver-reset",true) || !versions(c)) return false;
    c->item[CamItemCsid].known=c->item[CamItemCsid].touched=c->pipe.rx_on=true;
    csid_reset(c);
    set(c,CamCsid,CsidRxCfg0,receiver_input(c),~0u);
    set(c,CamCsid,CsidRxCfg1,1,~0u);                    // correct single bit errors in packet headers
    if (is_main(c)) {                                   // new bits here, and they only choose what is shown: no reason to stop
        wr(c,CamCsid,CsidCapture,receiver_capture(c));
        c->pipe.capture=rd(c,CamCsid,CsidCapture);
    } else set(c,CamCsid,CsidCapture,receiver_capture(c),~0u);
    wr(c,CamCsid,CsidRxMask,~0u);                       // the status bits; the interrupt itself stays off at the GIC
    wr(c,CamCsid,CsidTopMask,~0u);
    wr(c,CamCsid,CsidRxClear,~0u);
    wr(c,CamCsid,CsidIrqCmd,1);
    return !c->bad;
}

// ---- CSIPHY2, 5 or 1, v2.1.3 all; 2 and 5 as D-PHY, four lanes and the clock ----
#define SETTLE 0xffff
static const struct {uint16_t reg,value;} phy_data[]={{0x94,0},{0xa0,0},{0x90,0x0f},{0x98,8},{0x94,7},{0x30,0},{0x00,0x8e},{0x38,0xfe},{0x2c,1},
    {0x34,0x0f},{0x1c,0x0a},{0x14,0x60},{0x3c,0xb8},{0x04,0x0c},{0x20,0},{0x08,SETTLE},{0x10,0x52}};
static const struct {uint16_t reg,value;} phy_clock[]={{0x94,0},{0xa0,0},{0x90,0x0f},{0x98,8},{0x94,7},{0x30,0},{0x28,4},{0x00,0x80},{0x0c,0xff},
    {0x38,0x1f},{0x2c,1},{0x34,0x0f},{0x1c,0x0a},{0x14,0x60},{0x3c,0xb8},{0x04,0x0c},{0x20,0},{0x08,SETTLE},{0x10,0x52}};
#define PHY_LANE(table,base) for (unsigned i=0;i<COUNT(table);i++) { \
        wr(c,phy(c),(base)+table[i].reg,table[i].value==SETTLE ? settle : table[i].value); \
        if (table[i].reg==0x94 && table[i].value) cam_hw_us(1); }
// The same block with three trios: Linux' lane_regs_sm8450_cphy with the row for up to 1500 Msym/s of cphy_rates_2_1_3, in its order.
static bool trios_on(struct cam_state *c)
{
    enum {Low=0x100, High};                             // of the settle time
    static const struct {uint16_t reg,value;} rate[]={{0x270,0},{0x274,0x03},{0x278,0x45},{0x288,0x20},{0x28c,0x30},{0x26c,0x3d},{0x290,0x02},{0x214,0x09}},
        all[]={{0x268,0xf1},{0x294,0x09},{0x2f4,0},{0x2f8,0},{0x2fc,0},{0x2f0,0},{0x2f0,0xef},{0x204,0},{0x20c,Low},{0x208,High},{0x210,0},{0x2e4,0},
            {0x2e8,0x7f},{0x2ec,0x7f},{0x218,0x3e},{0x21c,0x41},{0x220,0x41},{0x224,0x7f},{0x228,0},{0x22c,0},{0x264,0x01},{0x284,0},{0x244,0xb2},
            {0x310,0x35},{0x2bc,0xd0},{0x254,0},{0x240,0},{0x260,0xa8}};
    const uint32_t settle=cam_get(c->sensor,CamSettle);
    wr(c,phy(c),PHY(5),0x2a);                           // one odd bit for each trio
    wr(c,phy(c),PHY(6),1);
    wr(c,phy(c),PHY(7),0x7a);
    wr(c,phy(c),PHY(33),0);
    for (unsigned t=0;t<3;t++) for (unsigned i=0;i<COUNT(rate);i++)
        wr(c,phy(c),0x400*t+rate[i].reg,t && rate[i].reg==0x274 ? 0x07 : rate[i].value);
    wr(c,phy(c),PHY(35),0);
    for (unsigned t=0;t<3;t++) for (unsigned i=0;i<COUNT(all);i++) {
        wr(c,phy(c),0x400*t+all[i].reg,all[i].value==Low ? settle&255 : all[i].value==High ? settle>>8 : all[i].value);
        if (all[i].reg==0x268 || all[i].value==0xef) cam_hw_us(100);
        else if (all[i].reg==0x2f0) cam_hw_us(2);
    }
    cam_hw_us(100);
    wr(c,phy(c),PHY(0),0x0e);                           // out of the trios' reset: 3.05 ms
    cam_hw_ms(4);
    for (unsigned t=0;t<3;t++) c->pipe.trio[t]=rd(c,phy(c),TRIO_STATUS(t));
    for (unsigned i=11;i<22;i++) wr(c,phy(c),PHY(i),0); // no interrupts
    return poll(c,phy(c),PHY(5),0xff,0x2a,0,"receiver trios did not switch on");
}
static bool phy_on(struct cam_state *c)
{
    const uint32_t settle=cam_get(c->sensor,CamSettle);
    if (!phase(c,phy_text(c,PhyOn),true)) return false;
    c->item[CamItemPhy].known=c->item[CamItemPhy].touched=c->pipe.phy_on=true;
    wr(c,phy(c),PHY(0),1);
    cam_hw_ms(5);
    wr(c,phy(c),PHY(0),0);
    wr(c,phy(c),PHY(6),2);                              // the status words show the version
    c->pipe.phy_version=0;
    for (unsigned i=0;i<4;i++) c->pipe.phy_version|=(rd(c,phy(c),PHY_STATUS(12+i))&255)<<8*i;
    wr(c,phy(c),PHY(6),0);
    if (is_main(c)) return trios_on(c);
    wr(c,phy(c),PHY(5),0xd5);                           // lanes 0 to 3 and the clock
    wr(c,phy(c),PHY(6),1);
    wr(c,phy(c),PHY(7),2);
    wr(c,phy(c),PHY(0),0);
    wr(c,phy(c),PHY(5),0xd5);
    wr(c,phy(c),PHY(7),0x7a);
    wr(c,phy(c),PHY(6),1);
    PHY_LANE(phy_data,0x000)
    PHY_LANE(phy_clock,0xe00)
    PHY_LANE(phy_data,0x400)
    PHY_LANE(phy_data,0x800)
    PHY_LANE(phy_data,0xc00)
    for (unsigned i=11;i<22;i++) wr(c,phy(c),PHY(i),0); // no interrupts
    return poll(c,phy(c),PHY(5),0xff,0xd5,0,"receiver lanes did not switch on");
}
static bool sensor_stream(struct cam_state *c)
{
    if (!phase(c,"stream-on",true)) return false;
    c->pipe.stream_on=true;
    return sensor_write(c,0x0100,1,1);
}
static void receiver_look(struct cam_state *c)
{
    struct cam_pipe *p=&c->pipe;
    for (unsigned i=0;i<COUNT(p->phy_status);i++) p->phy_status[i]=rd(c,phy(c),PHY_STATUS(i));
    p->rx_irq=rd(c,CamCsid,CsidRxIrq);
    p->long_packet=rd(c,CamCsid,CsidLongPacket);
    p->short_packet=rd(c,CamCsid,CsidShortPacket);
    if (!is_main(c)) return;
    p->cphy_header=rd(c,CamCsid,CsidCphyHeader);
    for (unsigned t=0;t<3;t++) p->trio[3+t]=rd(c,phy(c),TRIO_STATUS(t));
}
// The header of the last line, type and length. C-PHY packs headers differently, and the headers of Qualcomm have a register of its own
// for them. Which of the two shows it here is a guess, so both are read and the one that makes sense is taken.
static uint32_t line_header(const struct cam_state *c)
{
    const struct cam_pipe *p=&c->pipe;
    return is_main(c) && (p->long_packet&0x3fffff)!=(RAW10<<16|c->shape.line) && (p->cphy_header&0x3f0000)==RAW10<<16 ? p->cphy_header : p->long_packet;
}
// What only the status word tells: lost trios, bad headers, a receiver that is too slow, unknown data (cam_ife_csid_lite680.h, its fatal ones).
#define RX_TROUBLE 0x19fa800u
// Counts for a while. No path is open, so nothing is written to memory.
static bool measure_stream(struct cam_state *c)
{
    struct cam_pipe *p=&c->pipe;
    const uint32_t lines=c->shape.height;
    cam_hw_ms(100);                                     // three frames for the lanes to settle
    if (!phase(c,"count",false)) return false;
    p->sensor_frame[0]=sensor_read(c,0x0004)&255;
    wr(c,CamCsid,CsidRxClear,~0u);
    wr(c,CamCsid,CsidIrqCmd,1);
    const uint32_t packets=rd(c,CamCsid,CsidPackets),ecc=rd(c,CamCsid,CsidEcc),crc=rd(c,CamCsid,CsidCrc);
    const uint64_t start=cam_hw_ns();
    for (unsigned i=0;i<10 && !c->bad;i++) {
        const char *why=cam_hw_stop();
        if (why) return stop(c,why,CamWindows,0,0,0);
        cam_hw_ms(30);
    }
    p->packets=rd(c,CamCsid,CsidPackets)-packets;
    p->window_ms=(unsigned)((cam_hw_ns()-start)/1000000);
    p->ecc=rd(c,CamCsid,CsidEcc)-ecc;
    p->crc=rd(c,CamCsid,CsidCrc)-crc;
    receiver_look(c);
    p->sensor_frame[1]=sensor_read(c,0x0004)&255;
    if (c->bad) return false;
    if (!p->packets) return stop(c,"no packets",CamCsid,CsidPackets,0,lines*9);
    if (p->crc) return stop(c,"packets with errors",CamCsid,CsidCrc,p->crc,0);
    // Of the main camera the header is only shown, see line_header().
    if (!is_main(c) && (p->long_packet&0x3fffff)!=(RAW10<<16|c->shape.line)) return stop(c,is_front(c) ? "lines are not 4100 bytes of RAW10" : "lines are not 2540 bytes of RAW10",
                                                                          CamCsid,CsidLongPacket,p->long_packet,RAW10<<16|c->shape.line);
    // All lines in each of nine frames. Half of that is enough to go on.
    return p->packets>=lines*9/2 || stop(c,"too few packets",CamCsid,CsidPackets,p->packets,lines*9);
}

// ---- Frames: which slot is written, which one is the newest, who reads ----
static struct cam_ring rings[CamSensors];               // a set of frames for each sensor
bool cam_frame_hold(unsigned sensor,unsigned *slot,struct cam_frame_header *h)
{
    if (sensor>=CamSensors) return false;
    struct cam_ring *const ring=&rings[sensor];
    const struct cam_shape g=cam_shape(sensor);
    for (unsigned n=0;n<100;n++) {
        const uint32_t latest=__atomic_load_n(&ring->latest,__ATOMIC_SEQ_CST);
        if (!latest) return false;
        const unsigned s=latest-1;
        __atomic_add_fetch(&ring->held[s],1,__ATOMIC_SEQ_CST);
        if (__atomic_load_n(&ring->latest,__ATOMIC_SEQ_CST)==latest) {
            const struct cam_frame *f=&ring->frame[s];
            const uint32_t bytes=g.stride*g.shown,missing=g.pieces-f->leaves;      // pieces: those of what is handed out, less the missing ones
            *h=(struct cam_frame_header){CAM_MAGIC,sizeof *h,g.width,g.shown,g.stride,g.bayer,bytes,f->sequence,f->exposure,f->gain,f->pattern,bytes/CAM_LEAF-missing,
                                         f->by_frame,sensor,f->ns};
            *slot=s;
            return true;
        }
        cam_frame_release(sensor,s);                    // a newer one came, and this slot may be next in line
    }
    return false;
}
const void *cam_frame_data(unsigned sensor,unsigned slot)
{
    return (const uint8_t *)cam_hw_frame(sensor,slot)+cam_shape(sensor).skip*rings[sensor].frame[slot].apart;
}
void cam_frame_release(unsigned sensor,unsigned slot)
{
    if (sensor<CamSensors && slot<CAM_SLOTS) __atomic_sub_fetch(&rings[sensor].held[slot],1,__ATOMIC_SEQ_CST);
}
uint32_t cam_frames_done(unsigned sensor) {return sensor<CamSensors ? __atomic_load_n(&rings[sensor].sequence,__ATOMIC_RELAXED) : 0;}

#define UNWRITTEN 0x5a5a5a5au
static bool last_line(const struct cam_state *c,unsigned slot)  // has the engine been at the last pixels of the last line?
{
    const uint32_t *w=(const uint32_t *)((const uint8_t *)cam_hw_frame(c->sensor,slot)+c->shape.frame-16);
    cam_hw_flush(w,12);
    return w[0]!=UNWRITTEN || w[1]!=UNWRITTEN || w[2]!=UNWRITTEN;
}
// Puts a mark into every 4 KiB piece and at the very end. Nothing else of a frame is ever written by this side.
// It runs between two frames, for the main camera within 6 ms: so each pass over the pieces waits for memory once and not for each.
static void mark(const struct cam_state *c,unsigned slot)
{
    uint8_t *b=cam_hw_frame(c->sensor,slot),*end=b+c->shape.frame-16;
    for (unsigned pass=0;pass<2;pass++) {               // first: the cache may still hold these lines from before the last frame
        cam_hw_flush_each(b,c->shape.frame,CAM_LEAF);
        cam_hw_flush(end,12);
        if (pass) break;
        for (unsigned at=0;at<c->shape.frame;at+=CAM_LEAF) *(uint32_t *)(b+at)=UNWRITTEN;
        for (unsigned i=0;i<3;i++) ((uint32_t *)end)[i]=UNWRITTEN;
    }
}
static unsigned written(const struct cam_state *c,unsigned slot)
{
    const uint8_t *b=cam_hw_frame(c->sensor,slot);
    unsigned n=0;
    cam_hw_flush(b,c->shape.frame);
    for (unsigned at=0;at<c->shape.frame;at+=CAM_LEAF) n+=*(const uint32_t *)(b+at)!=UNWRITTEN;
    return n;
}
static bool memory(struct cam_state *c,unsigned slots)
{
    const struct cam_shape *g=&c->shape;
    struct cam_ring *const ring=&rings[c->sensor];
    if (!phase(c,"memory",false)) return false;
    if (g->line*4!=g->width*5 || g->pages>CAM_MOST_PAGES || g->pages*CAM_CPU_PAGE>=g->step || 2+g->tables*CAM_SLOTS>CAM_TABLES(c->sensor) || (CAM_IOVA&(g->step-1)))
        return stop(c,"frame geometry",CamWindows,0,g->pages,g->tables);
    __atomic_store_n(&ring->latest,0,__ATOMIC_SEQ_CST);
    for (unsigned s=0,ms=0;s<CAM_SLOTS;s++) while (__atomic_load_n(&ring->held[s],__ATOMIC_SEQ_CST)) {
        if (ms++>=500) return stop(c,"an old frame is still being read",CamWindows,0,s,0);
        cam_hw_ms(1);
    }
    if (!cam_hw_reserve(c->sensor,slots)) return stop(c,"no memory for the frames",CamWindows,0,slots,0);
    for (unsigned s=0;s<slots;s++) {
        mark(c,s);
        cam_hw_flush(cam_hw_frame(c->sensor,s),g->pages*CAM_CPU_PAGE);  // also what the kernel wrote when it cleared the pages
    }
    return route_tables(c,slots);
}

// ---- Write engine, master 0, fed by path 0 of the receiver ----
static void aim(struct cam_state *c,unsigned slot) {set(c,CamIfe,WmAddress,frame_iova(c,slot),~0u);}
// The engine takes the address at the next frame boundary, and writes exactly one frame for it.
static void take(struct cam_state *c) {wr(c,CamCsid,CsidUpdate,1u<<4|1u<<20);}
static bool engine_on(struct cam_state *c)
{
    const bool by_frame=c->pipe.by_frame=cam_get(c->sensor,CamByFrame);
    if (!phase(c,"camera-noc-300",true) || !rcg_on(c,NocRcg,rcg_fast(c,NocRcg)) || !phase(c,"smmu-route",true) || !route(c,route_install)) return false;
    if (!phase(c,"write-engine",true)) return false;
    c->item[CamItemEngine].known=c->item[CamItemEngine].touched=true;
    for (unsigned i=0;i<2;i++) {set(c,CamIfe,IfeTopMask+4*i,0,~0u);set(c,CamIfe,IfeBusMask+4*i,0,~0u);}
    // By lines: 1536 lines of 159 units of 16 bytes (front 2464 of 257, main 3072 of 320), as Qualcomm sets this block up. By frame: no limit here, only the SMMU's.
    set(c,CamIfe,WmCfg,0,~0u);
    set(c,CamIfe,WmImage0,by_frame ? 0xffff : c->shape.height<<16|c->shape.stride/16,~0u);
    set(c,CamIfe,WmImage1,0,~0u);
    set(c,CamIfe,WmImage2,by_frame ? 0xffff : c->shape.stride,~0u);
    set(c,CamIfe,WmPacker,0,~0u);
    set(c,CamIfe,WmIncrement,0,~0u);                    // a frame without a new address would land on the same one
    set(c,CamIfe,WmPrefetch,0,~0u);                     // no reads ahead into the pages that are not there
    // Which frames count. These read as 0 whatever was written (0x43c, on the phone), and say nothing about where data goes.
    wr(c,CamIfe,WmDropPattern,1);
    wr(c,CamIfe,WmDropPeriod,0);
    wr(c,CamIfe,WmIrqPattern,1);
    wr(c,CamIfe,WmIrqPeriod,0);
    aim(c,0);
    if (!route(c,route_check)) return false;            // all of it once more, then the switch
    c->pipe.engine_on=true;
    set(c,CamIfe,WmCfg,by_frame ? 1u<<16|1u : 1u,~0u);
    // Path 0: the bare RAW10 packets of channel 0.
    set(c,CamCsid,Rdi0DropPeriod,0,~0u);
    set(c,CamCsid,Rdi0Cfg0,0xfu<<12|RAW10<<16,~0u);
    set(c,CamCsid,Rdi0Cfg1,1u<<15,~0u);
    set(c,CamCsid,Rdi0IrqPeriod,0,~0u);
    set(c,CamCsid,Rdi0IrqPattern,1,~0u);
    wr(c,CamCsid,Rdi0Ctrl,0);
    if (c->bad) return false;
    c->pipe.rdi_on=true;
    set(c,CamCsid,Rdi0Cfg0,1u<<31|0xfu<<12|RAW10<<16,~0u);
    wr(c,CamCsid,Rdi0Mask,~0u);
    wr(c,CamCsid,Rdi0Clear,~0u);
    wr(c,CamCsid,CsidDoneMask,~0u);
    wr(c,CamCsid,CsidDoneClear,~0u);
    wr(c,CamCsid,CsidIrqCmd,1);
    take(c);
    wr(c,CamCsid,Rdi0Ctrl,1);                           // from the next start of a frame
    return !c->bad;
}
static uint32_t engine_status(struct cam_state *c)
{
    struct cam_pipe *p=&c->pipe;
    const uint32_t done=rd(c,CamCsid,CsidDoneIrq),rdi=rd(c,CamCsid,Rdi0Irq);
    if (c->bad) return 0;
    if (done) wr(c,CamCsid,CsidDoneClear,done);
    if (rdi) wr(c,CamCsid,Rdi0Clear,rdi);
    if (done|rdi) wr(c,CamCsid,CsidIrqCmd,1);
    p->buf_done|=done;
    p->rdi_irq|=rdi;
    p->violation[0]|=rd(c,CamIfe,IfeViolation);
    p->violation[1]|=rd(c,CamIfe,IfeOverflow);
    p->violation[2]|=rd(c,CamIfe,IfeImage);
    p->engine_at=rd(c,CamIfe,WmAt);
    return done;
}
static bool wait_frame(struct cam_state *c,unsigned slot)
{
    const uint64_t start=cam_hw_ns();
    for (;;) {
        const char *why=cam_hw_stop();
        const uint32_t done=engine_status(c);
        if (!route_healthy(c)) return false;
        if (why) return stop(c,why,CamWindows,0,0,0);
        if (done&DONE_RDI0) return true;
        if (last_line(c,slot)) {                          // complete: the report should follow at once
            for (unsigned i=0;i<3 && !c->bad;i++) {
                cam_hw_ms(1);
                if (engine_status(c)&DONE_RDI0) return true;
            }
            c->pipe.no_done++;
            return !c->bad;
        }
        if (cam_hw_ns()-start>500000000) {
            receiver_look(c);
            return stop(c,"no frame arrived",CamIfe,WmAt,c->pipe.engine_at,frame_iova(c,slot));
        }
        cam_hw_ms(1);
    }
}
static bool capture(struct cam_state *c,struct cam_shot *shot,unsigned slots,uint32_t limit)
{
    struct cam_pipe *p=&c->pipe;
    struct cam_ring *const ring=&rings[c->sensor];
    const struct cam_shape *g=&c->shape;
    unsigned slot=0;
    if (!phase(c,"frames",false)) return false;
    for (;;) {
        if (!wait_frame(c,slot)) return false;
        const uint64_t now=cam_hw_ns();
        const struct cam_shot was=*shot;
        const bool last=(limit && p->frames+1>=limit) || __atomic_load_n(&stream_stop,__ATOMIC_ACQUIRE);
        // The next address first: there are only a few milliseconds before the next frame. One slot is being written, one
        // is the newest, the rest may be in a reader's hands.
        unsigned next=slots;
        if (!last) {
            const uint32_t latest=__atomic_load_n(&ring->latest,__ATOMIC_SEQ_CST);
            for (unsigned s=0;s<slots && next==slots;s++)
                if (s!=slot && s+1!=latest && !__atomic_load_n(&ring->held[s],__ATOMIC_SEQ_CST)) next=s;
            mark(c,next<slots ? next : slot);
            aim(c,next<slots ? next : slot);
            take(c);
            if (c->bad) return false;
        } else {
            wr(c,CamCsid,Rdi0Ctrl,0);
            if (c->bad) return false;
        }
        p->frames++;
        if (!p->first_ns) p->first_ns=now;
        p->last_ns=now;
        if (!last && next==slots) p->reused++;          // everything is held: this one is written over
        else {
            p->leaves=written(c,slot);
            // Lines without padding end 6 KiB earlier (front 29), that is one piece less (front seven). The main camera's have none.
            const uint32_t padding=(g->stride-g->line)*g->height;
            if (p->leaves+padding/CAM_LEAF<g->pieces) p->partial++;
            else {
                const uint32_t apart=p->by_frame && !last_line(c,slot) ? g->line : g->stride;
                ring->frame[slot]=(struct cam_frame){__atomic_add_fetch(&ring->sequence,1,__ATOMIC_RELAXED),was.exposure,was.gain,was.pattern,p->leaves,
                                                    p->by_frame,apart,now};
                __atomic_store_n(&ring->latest,slot+1,__ATOMIC_SEQ_CST);
            }
        }
        if (last) break;
        if (next<slots) slot=next;
        if (!sensor_shot(c,shot,shot_now(c),false)) return false;
    }
    receiver_look(c);
    if (p->partial && p->partial==p->frames) return stop(c,"no frame was complete",CamIfe,WmAt,p->leaves,g->pieces);
    return !c->bad;
}
// A few numbers about the newest frame, for the status line: mean of each position in the 2x2 cell, and how many lines are
// the same as the one two above. In a test pattern of vertical bars that is all of them.
static void measure(struct cam_state *c)
{
    struct cam_pipe *p=&c->pipe;
    struct cam_frame_header h;
    unsigned slot;
    if (!cam_frame_hold(c->sensor,&slot,&h)) return;
    const uint8_t *b=cam_frame_data(c->sensor,slot);
    const uint32_t line=h.width*5/4;
    uint64_t sum[4]={0};
    p->same_rows=0;
    for (unsigned y=0;y<h.height;y++) {
        const uint8_t *row=b+y*h.stride;
        for (unsigned x=0;x<line;x+=5) for (unsigned i=0;i<4;i++) sum[(y&1)<<1|(i&1)]+=(uint32_t)row[x+i]<<2|(row[x+4]>>2*i&3);
        if (y>1) p->same_rows+=!memcmp(row,row-2*h.stride,line);
    }
    for (unsigned i=0;i<4;i++) p->mean[i]=(unsigned)(sum[i]/(h.width*h.height/4));
    cam_frame_release(c->sensor,slot);
}

// ---- Down: first the source and the engine, while everything still has its clock ----
static void picture_down(struct cam_state *c)
{
    struct cam_pipe *p=&c->pipe;
    if (p->rdi_on) {                                    // the frame in flight may finish: two frame times
        phase(c,"frames-end",false);
        wr(c,CamCsid,Rdi0Ctrl,0);
        settle(c);
        cam_hw_ms(70);
    }
    if (p->stream_on) {
        p->stream_on=false;
        phase(c,"stream-off",false);
        if (c->cci_open) sensor_write(c,0x0100,0,1);
        settle(c);
        cam_hw_ms(40);
    }
    if (p->engine_on) {
        p->engine_on=false;
        phase(c,"write-engine-off",false);
        route_healthy(c);
        settle(c);
        const uint32_t at=rd(c,CamIfe,WmAt);
        cam_hw_ms(5);
        poll(c,CamIfe,WmAt,~0u,at,0,"write engine is still moving");
        settle(c);
        set(c,CamIfe,WmCfg,0,~0u);
        settle(c);
    }
    if (p->rdi_on) {
        p->rdi_on=false;
        set(c,CamCsid,Rdi0Cfg0,0xfu<<12|RAW10<<16,~0u);
        settle(c);
    }
    if (p->phy_on) {
        p->phy_on=false;
        phase(c,phy_text(c,PhyOff),false);
        wr(c,phy(c),PHY(5),0);
        wr(c,phy(c),PHY(6),0);
        settle(c);
    }
    if (p->rx_on) {
        p->rx_on=false;
        phase(c,"receiver-off",false);
        csid_reset(c);
        settle(c);
    }
}
