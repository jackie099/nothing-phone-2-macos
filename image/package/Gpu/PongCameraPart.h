// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included by PongCameraCore.c. What differs between the three cameras, and nothing else. The rest of the sequence asks here, so all
// get the same steps in the same order with the same checks. All of it is in functions: tools/pong-patch can change them live.
//
// Sources. "stock" is notes' dts/board17.dts (board) and dts/stock-cape.dts (chip), "Linux" this phone's kernel 7.3.
//                  back, S5KJN1                    front, IMX615                 where the front's numbers come from
//   sensor         I2C 0x2d on CCI1 master 0       I2C 0x10 on CCI0 master 0     stock cam-sensor1 (4963), Linux camera@10 (825)
//   receiver       CSIPHY2, 4 lanes 806.4 Mbit/s   CSIPHY5, 4 lanes 2107.2       stock csiphy-sd-index 5, Linux camss port 5
//   clock, reset   MCLK2 GPIO102, GPIO117          MCLK5 GPIO105, GPIO118        stock gpios 0x69, 0x76; Linux 836, 1575
//   I2C pins       GPIO114, GPIO115                GPIO110, GPIO111              stock cci0_active (chip 4516); Linux cci0_default
//   digital        ldoi2 1056 mV                   ldoj1 1104 mV                 board 2966: min = max = init
//   analog         ldoi6 2800 mV                   ldoi3 2904 mV                 board 2891: min = max = init
//   I/O            ldoj3 1800 mV                   ldoj3 1800 mV                 board 3002: min = max = init
// Who else is on the front's rails: ldoj1 and ldoi3 only its own EEPROM (board 4955, 4957). ldoj3 is the I/O supply of all three
// cameras and their EEPROMs (4958 to 5164) and of nothing else. No other camera has power while one of ours runs.
//
//                  main, IMX890                    where the numbers come from
//   sensor         I2C 0x10 on CCI0 master 1       stock cam-sensor0 (5050), Linux camera@10 of the other bus (762)
//   receiver       CSIPHY1, three trios of         stock csiphy-sd-index 1 and the record's mode, Linux camss port 1 (2018)
//                  C-PHY, 1392 Msym/s each
//   clock, reset   MCLK1 GPIO101, GPIO24           stock gpios 0x65, 0x18; Linux 762 to 813
//   I2C pins       GPIO112, GPIO113                stock cci1_active (chip 4546)
//   digital        ldoi1 1104 mV                   board 2861: min = max = init
//   analog         ldoj5 2800 mV                   board 3036: min = max = init
//   I/O            ldoj3 1800 mV                   as above
//   custom         ldoi5 1780 mV                   cam-sensor0: min = max = 0x1b2920. The regulator itself may go from 1504 to 2800
//                                                  (2925), and the EEPROM's node says 1856. 1780 is what Linux uses
//   focus motor    ldoi7 2800 mV, I2C 0x0c on      cam-sensor0 and actuator0: min = max = 0x2ab980. Regulator 2800 to 2960
//                  the sensor's bus                Off unless kern.pong_camera_focus is set
// Who else is on them: ldoi1, ldoi5, ldoj5 only its own EEPROM (5037 to 5039), ldoi7 the motor and that EEPROM (5006, 5036).
static bool is_front(const struct cam_state *c) {return c->sensor==CamFront;}
static bool is_main(const struct cam_state *c) {return c->sensor==CamMain;}
static uint32_t of(const struct cam_state *c,uint32_t back,uint32_t front,uint32_t main) {return is_main(c) ? main : is_front(c) ? front : back;}

struct cam_shape cam_shape(unsigned sensor)
{
    // Front: the only mode that ran under Linux (30 a second, no errors, exact bars). The stock file has no mode near 2032x1536 for
    // it: 6560x4928, 3280x2464, 3280x1856. Main: the same story, 4096x3072 is four pixels in one. Its lines need no padding.
    struct cam_shape s={.width=2032,.height=1536,.step=0x00800000,.skip=0,.bayer=1};
    if (sensor==CamFront) s=(struct cam_shape){.width=3280,.height=2464,.step=0x01000000,.skip=1,.bayer=0};
    if (sensor==CamMain) s=(struct cam_shape){.width=4096,.height=3072,.step=0x01000000,.skip=1,.bayer=0};
    s.line=s.width*5/4;
    s.stride=(s.line+15)&~15u;
    s.frame=s.stride*s.height;
    s.pieces=(s.frame+CAM_LEAF-1)/CAM_LEAF;
    s.pages=(s.frame+CAM_CPU_PAGE-1)/CAM_CPU_PAGE;
    s.tables=(s.pieces+511)/512;
    s.shown=s.height-2*s.skip;
    return s;
}

// ---- Register windows ----
static unsigned cci(const struct cam_state *c) {return of(c,CamCci,CamCci0,CamCci0);}
static unsigned master(const struct cam_state *c) {return of(c,0,0,1);}         // which of the block's two buses
static unsigned phy(const struct cam_state *c) {return of(c,CamPhy,CamPhy5,CamPhy1);}
static uint32_t phy_number(const struct cam_state *c) {return of(c,2,5,1);}
// CSID RX_CFG0: number of lanes less one, which lane is which, the CSIPHY, and for the main camera "three wires" (cam_ife_csid_lite680.h
// phy_type_shift). Capture: the header of the last RAW10 packet and the last frame marker, there also the header as C-PHY sends it.
static uint32_t receiver_input(const struct cam_state *c) {return (is_main(c) ? 2u|0x210u<<4|1u<<24 : 3u|0x3210u<<4)|(phy_number(c)+1)<<20;}
static uint32_t receiver_capture(const struct cam_state *c) {return is_main(c) ? 7u|RAW10<<4|RAW10<<20 : 3u|RAW10<<4;}

// ---- Clocks ----
enum {RcgCount=CamItemRcgCsid-CamItemRcgAhb+1, ClkCount=CamItemClkTimer-CamItemClkNoc+1, RailCount=CamItemRailFocus-CamItemRailCore+1,
      PinCount=CamItemPinReset-CamItemPinMclk+1};
enum {BaseRcgs=4, BaseClocks=4, NocRcg=1};      // the first ones are those of steps 0 and 1, the others the picture path's
CAM_ASSERT(RcgCount==8 && ClkCount==11 && RailCount==5 && PinCount==4 && CamItemRcgMclk-CamItemRcgAhb==BaseRcgs-1 && CamItemRcgNoc-CamItemRcgAhb==NocRcg &&
           CamItemClkMclk-CamItemClkNoc==BaseClocks-1 && CamItemRcgCsid+1==CamItemClkNoc && CamItemClkTimer+1==CamItemRailCore && CamItemPinReset==CamItems-1 &&
           CamVoteFocus-CamVoteCore==CamItemRailFocus-CamItemRailCore,"items are in groups");
#define NOWHERE 0xfffffffcu         // on no list: an access stops the operation
static uint32_t rcg_reg(const struct cam_state *c,unsigned i)
{
    switch (CamItemRcgAhb+i) {
    case CamItemRcgAhb: return RcgAhb;
    case CamItemRcgNoc: return RcgNoc;
    case CamItemRcgCci: return of(c,RcgCci,RcgCci0,RcgCci0);
    case CamItemRcgMclk: return of(c,RcgMclk,RcgMclk5,RcgMclk1);
    case CamItemRcgRx: return RcgRx;
    case CamItemRcgTimer: return of(c,RcgTimer,RcgTimer5,RcgTimer1);
    case CamItemRcgLite: return RcgLite;
    case CamItemRcgCsid: return RcgCsid;
    }
    return NOWHERE;
}
// Linux sets HW_CLK_CTRL (CFG bit 20) on some of these SM8475 clocks. mclk2 is one of them, mclk1 and mclk5 are not (camcc-sm8450.c 3132 and on).
static bool rcg_hw(const struct cam_state *c,unsigned i)
{
    switch (CamItemRcgAhb+i) {
    case CamItemRcgNoc: case CamItemRcgCci: case CamItemRcgRx: return true;
    case CamItemRcgMclk: return of(c,true,false,false);
    }
    return false;
}
// The setting that runs from PLL0: camnoc_axi at 300 MHz (even / 2), the others at 400 MHz (cphy_rx main / 3, the rest odd / 1).
// Enough for the front, too: Linux' sums for 3280x2464 at 30 give 263 MHz for the receiver and 135 MHz behind it. And for the main
// camera: a quarter of its 1392 Msym/s is 348 MHz. Its trios bring 199 million words of 16 bits a second each.
static uint32_t rcg_fast(const struct cam_state *c,unsigned i)
{
    (void)c;
    switch (CamItemRcgAhb+i) {
    case CamItemRcgNoc: return 0x203;
    case CamItemRcgRx: return 0x105;
    case CamItemRcgTimer: case CamItemRcgLite: case CamItemRcgCsid: return 0x301;
    }
    return 0;
}
static uint32_t clk_reg_of(const struct cam_state *c,unsigned i)
{
    switch (CamItemClkNoc+i) {
    case CamItemClkNoc: return ClkNoc;
    case CamItemClkAhb: return ClkAhb;
    case CamItemClkCci: return of(c,ClkCci,ClkCci0,ClkCci0);
    case CamItemClkMclk: return of(c,ClkMclk,ClkMclk5,ClkMclk1);
    case CamItemClkLiteAhb: return ClkLiteAhb;
    case CamItemClkCpasLite: return ClkCpasLite;
    case CamItemClkLite: return ClkLite;
    case CamItemClkCsid: return ClkCsid;
    case CamItemClkRx: return ClkRx;
    case CamItemClkPhy: return of(c,ClkPhy,ClkPhy5,ClkPhy1);
    case CamItemClkTimer: return of(c,ClkTimer,ClkTimer5,ClkTimer1);
    }
    return NOWHERE;
}

// ---- Pins ----
static uint32_t pin_reg(const struct cam_state *c,unsigned i)
{
    switch (CamItemPinMclk+i) {
    case CamItemPinMclk: return 0x1000u*of(c,CamPinMclk,CamPinFrontMclk,CamPinMainMclk);
    case CamItemPinSda: return 0x1000u*of(c,CamPinSda,CamPinFrontSda,CamPinMainSda);
    case CamItemPinScl: return 0x1000u*of(c,CamPinScl,CamPinFrontScl,CamPinMainScl);
    case CamItemPinReset: return 0x1000u*of(c,CamPinReset,CamPinFrontReset,CamPinMainReset);
    }
    return NOWHERE;
}

// ---- Rails. Exact stock setpoints, and the same in Linux. ----
// ldoi3 has to be 2904: under Linux a vote of 2912 mV reset this phone (notes/pmos-setup.md, "r31 reset the phone").
// ldoi5: 1780 and not the regulator's own first value of 1856, see the table above.
enum {RailCore, RailAnalog, RailIo, RailCustom, RailFocus};
static unsigned rails(const struct cam_state *c) {return is_main(c) ? RailCount : RailIo+1;}      // the last two are the main camera's alone
static unsigned votes(const struct cam_state *c) {return CamVoteCore+rails(c);}
static uint32_t rail_mv(const struct cam_state *c,unsigned i)
{
    switch (i) {
    case RailCore: return of(c,1056,1104,1104);
    case RailAnalog: return of(c,2800,2904,2800);
    case RailIo: return 1800;
    case RailCustom: return of(c,0,0,1780);
    case RailFocus: return of(c,0,0,2800);
    }
    return 0;
}
enum {RailName, RailUp, RailDown};
static const char *rail_text(const struct cam_state *c,unsigned i,unsigned form)
{
#define RAIL(name) {name,"rail-" name,"off-" name}
    static const char *const text[CamSensors][RailCount][3]={
        {RAIL("ldoi2"),RAIL("ldoi6"),RAIL("ldoj3")},{RAIL("ldoj1"),RAIL("ldoi3"),RAIL("ldoj3")},
        {RAIL("ldoi1"),RAIL("ldoj5"),RAIL("ldoj3"),RAIL("ldoi5"),RAIL("ldoi7")}};
#undef RAIL
    return i<rails(c) ? text[c->sensor][i][form] : "no rail";
}
static const char *vote_name(const struct cam_state *c,unsigned v)
{
    return v==CamVoteMxc ? "mxc.lvl" : v==CamVoteMmcx ? "mmcx.lvl" : rail_text(c,v-CamVoteCore,RailName);
}
static unsigned vote_type(unsigned v) {return v==CamVoteMxc || v==CamVoteMmcx ? 3 : 4;}    // a level, or a regulator

// ---- The sensor's own order. Stock and Linux disagree, so there is no default: the operation number names one. ----
enum {End, ResetLow, ResetHigh, Rail, RailOff, MclkPin, BusPins, MclkOn, MclkOff, Wait};
struct cam_step {uint8_t what,arg;};
struct cam_order {uint8_t mclk_ma, modes; struct cam_step up[16],down[12];};    // modes: which rails get an HPM request
static struct cam_order power_order(unsigned sensor,bool stock)
{
    static const struct cam_order orders[CamSensors][2]={{
        // s5kjn1.c power_on/power_off and sm8475-nothing-pong.dts. This is the order the plan asks for.
        {2, 1u<<RailCore|1u<<RailAnalog|1u<<RailIo,
         {{ResetLow,0},{Rail,RailCore},{Wait,2},{Rail,RailAnalog},{Rail,RailIo},{BusPins,0},{MclkPin,0},{MclkOn,0},{ResetHigh,0},{Wait,15}},
         {{ResetLow,0},{MclkOff,0},{RailOff,RailIo},{RailOff,RailAnalog},{Wait,2},{RailOff,RailCore}}},
        // The S5KJN1 record in the stock camera libraries, without its autofocus rail. Only ldoi2 has a mode list in board17.dts.
        {6, 1u<<RailCore,
         {{ResetLow,0},{MclkPin,0},{Wait,1},{Rail,RailIo},{Rail,RailCore},{Wait,1},{Rail,RailAnalog},{Wait,1},{ResetHigh,0},{Wait,1},{MclkOn,0},{Wait,10},{BusPins,0}},
         {{MclkOff,0},{Wait,1},{ResetLow,0},{Wait,1},{RailOff,RailAnalog},{Wait,1},{RailOff,RailCore},{Wait,1},{RailOff,RailIo}}},
    },{
        // imx615.c power_on/power_off (supplies vana, vdig, vio) and sm8475-nothing-pong.dts.
        {2, 1u<<RailCore|1u<<RailAnalog|1u<<RailIo,
         {{ResetLow,0},{Rail,RailAnalog},{Rail,RailCore},{Rail,RailIo},{BusPins,0},{MclkPin,0},{MclkOn,0},{Wait,1},{ResetHigh,0},{Wait,10}},
         {{MclkOff,0},{ResetLow,0},{Wait,1},{RailOff,RailIo},{RailOff,RailCore},{RailOff,RailAnalog}}},
        // The IMX615 record in the stock camera libraries: the same order. It differs in the drive of the clock pin, in which rails get a
        // mode (only ldoj1 has a mode list) and in the waits. Stock waits 1 ms after the reset, we wait 10 as Linux does.
        {6, 1u<<RailCore,
         {{ResetLow,0},{MclkPin,0},{Rail,RailAnalog},{Rail,RailCore},{Rail,RailIo},{Wait,1},{MclkOn,0},{ResetHigh,0},{Wait,10},{BusPins,0}},
         {{MclkOff,0},{ResetLow,0},{Wait,1},{RailOff,RailIo},{RailOff,RailCore},{RailOff,RailAnalog}}},
    },{
        // imx890.c 1284 to 1330 (supplies vcustom, vana, vdig, vio; the clock after the reset) and sm8475-nothing-pong.dts.
        {2, 1u<<RailCustom|1u<<RailAnalog|1u<<RailCore|1u<<RailIo,
         {{ResetLow,0},{Rail,RailCustom},{Rail,RailAnalog},{Rail,RailCore},{Rail,RailIo},{BusPins,0},{MclkPin,0},{Wait,1},{ResetHigh,0},{MclkOn,0},{Wait,10}},
         {{ResetLow,0},{MclkOff,0},{RailOff,RailIo},{RailOff,RailCore},{RailOff,RailAnalog},{RailOff,RailCustom}}},
        // The IMX890 record in the stock camera libraries: the same order. Only ldoi1 has a mode list. Stock waits 2 ms after the clock,
        // we wait 10 as Linux does. The focus motor is another record there: the sensor does not need it.
        {6, 1u<<RailCore,
         {{ResetLow,0},{MclkPin,0},{Rail,RailCustom},{Rail,RailAnalog},{Rail,RailCore},{Rail,RailIo},{Wait,1},{ResetHigh,0},{MclkOn,0},{Wait,10},{BusPins,0}},
         {{ResetLow,0},{MclkOff,0},{RailOff,RailIo},{RailOff,RailCore},{RailOff,RailAnalog},{RailOff,RailCustom}}},
    }};
    return orders[sensor<CamSensors ? sensor : 0][stock];
}

// ---- I2C and the chip ----
// The stock slave addresses are 0x5a, 0x20 and 0x20, with their read/write bit. The last two are on different buses.
static uint32_t slave(const struct cam_state *c) {return of(c,0x2d,0x10,0x10);}
static uint16_t id_reg(const struct cam_state *c) {return (uint16_t)of(c,0x0000,0x0016,0x0016);}
static uint32_t id_want(const struct cam_state *c) {return of(c,0x38e1,0x0615,0x0890);}
static const char *chip_name(const struct cam_state *c) {return is_main(c) ? "IMX890" : is_front(c) ? "IMX615" : "S5KJN1";}
#define MOTOR 0x0cu         // AK7377, the focus motor (Linux camera-lens@c)
static const char *no_answer(const struct cam_state *c)
{
    if (c->motor) return "no acknowledge from the focus motor, 0x0c";
    return is_front(c) || is_main(c) ? "no acknowledge from 0x10" : "no acknowledge from 0x2d";
}

// ---- Settings ----
struct cam_choice cam_choice(unsigned sensor,unsigned option)
{
    const bool f=sensor==CamFront,m=sensor==CamMain;
    switch (sensor<CamSensors ? option : CamOptions) {
    case CamPattern: return (struct cam_choice){"pattern",0,4,2};
    // Front: imx615.c, 8 lines to 48 less than the frame's 7606. 2290 lines are 10 ms, one period of lamps at 50 Hz.
    // Main: imx890.c, 8 lines to 48 less than the frame's 3812, a line is 8.714 us. 1148 lines are 10 ms.
    case CamExposure:
        if (m) return (struct cam_choice){"exposure",8,3764,1148};
        return f ? (struct cam_choice){"exposure",8,7558,2290} : (struct cam_choice){"exposure",4,4130,0x100};
    // Front: up to code 960, which is 1024/64 = 16 times. Main: up to 16128, which is 16384/256 = 64 times.
    case CamGain:
        if (m) return (struct cam_choice){"gain",0x20,0x800,0x80};
        return f ? (struct cam_choice){"gain",0x20,0x200,0x80} : (struct cam_choice){"gain",0x20,0x800,0xc0};
    case CamFrames: return (struct cam_choice){"frames",0,1000000,300};
    case CamByFrame: return (struct cam_choice){"by_frame",0,1,0};
    // Linux' formula for the link rate: 30 at 403.2 MHz, 29 at 1053.6 MHz, 28 at 1392 MHz.
    case CamSettle: return (struct cam_choice){"settle",10,60,m ? 28 : f ? 29 : 30};
    // The lens of the main camera: its EEPROM says which value is far away and which is the closest.
    case CamFocus: return (struct cam_choice){"focus",0,m ? 4095 : 0,0};
    }
    return (struct cam_choice){"none",1,0,0};           // no value fits
}
// 32 is a gain of one. The S5KJN1 takes that number, the IMX615 a code: gain = 1024/(1024-code), the IMX890 the same with 16384.
static uint32_t gain_code(const struct cam_state *c,uint32_t gain)
{
    if (is_main(c)) return 16384-(524288+gain/2)/gain;
    return is_front(c) ? 1024-(32768+gain/2)/gain : gain;
}

// ---- Names for the log and the status. Constant strings: another thread may read them while an operation runs. ----
static const char *item_name(const struct cam_state *c,unsigned item)
{
    static const char *const names[CamItems][CamSensors]={
#define X(name,back,front,main) [CamItem##name]={back,front,main},
        CAM_ITEM_LIST(X)
#undef X
    };
    return names[item][c->sensor];
}
enum {PhyLook, PhyOn, PhyOff, PhyName};
static const char *phy_text(const struct cam_state *c,unsigned form)
{
    static const char *const text[CamSensors][4]={{"look-csiphy2","csiphy2-on","csiphy2-off","csiphy2"},
        {"look-csiphy5","csiphy5-on","csiphy5-off","csiphy5"},{"look-csiphy1","csiphy1-on","csiphy1-off","csiphy1"}};
    return text[c->sensor][form&3];
}
const char *cam_who(unsigned sensor) {return sensor==CamMain ? "MAIN " : sensor==CamFront ? "FRONT " : "";}
