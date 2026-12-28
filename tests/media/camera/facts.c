// Prints the numbers that the shipped core file uses: "facts back" for sources.py, "facts front" for front.py, "facts main" for main.py.
#include "model.c"
#define S(name,value) printf("%s %llu\n",name,(unsigned long long)(value))
static void order_text(void)
{
    static const char *const on[CamSensors][4]={{"ldoi2","ldoi6","ldoj3"},{"ldoj1","ldoi3","ldoj3"},{"ldoi1","ldoj5","ldoj3","ldoi5"}};
    for (unsigned o=0;o<2;o++) {
        const struct cam_order order=power_order(cam,o);
        printf("order %s",o ? "stock" : "linux");
        for (unsigned half=0;half<2;half++) {
            if (half) printf(" /");
            for (const struct cam_step *s=half ? order.down : order.up;s->what!=End;s++)
                if (s->what==Rail || s->what==RailOff) printf(" %s%c",on[cam][s->arg],s->what==Rail ? '+' : '-');
                else if (s->what==ResetLow || s->what==ResetHigh) printf(" reset%c",s->what==ResetHigh ? '+' : '-');
                else if (s->what==MclkOn || s->what==MclkOff) printf(" mclk%c",s->what==MclkOn ? '+' : '-');
        }
        printf("\n");
    }
}
// What the front camera has of its own. Everything else is the back camera's, which ran on the phone.
static int front_facts(void)
{
    cam=CamFront;
    const struct cam_state c={.sensor=CamFront};
    S("cci base",cam_base[cci(&c)]);S("csiphy base",cam_base[phy(&c)]);
    S("rcg cci",rcg_reg(&c,2));S("rcg mclk",rcg_reg(&c,3));S("rcg timer",rcg_reg(&c,5));S("fast timer",rcg_fast(&c,5));
    S("clk cci",clk_reg_of(&c,2));S("clk mclk",clk_reg_of(&c,3));S("clk phy",clk_reg_of(&c,9));S("clk timer",clk_reg_of(&c,10));
    S("hw cci",rcg_hw(&c,2));S("hw mclk",rcg_hw(&c,3));S("hw timer",rcg_hw(&c,5));
    S("ldoj1 mV",rail_mv(&c,RailCore));S("ldoi3 mV",rail_mv(&c,RailAnalog));S("ldoj3 mV",rail_mv(&c,RailIo));
    S("sda pin",pin_reg(&c,1)>>12);S("scl pin",pin_reg(&c,2)>>12);S("mclk pin",pin_reg(&c,0)>>12);S("reset pin",pin_reg(&c,3)>>12);
    S("sda cfg",PIN_CFG(3,1,2,0));S("mclk mA linux",power_order(CamFront,false).mclk_ma);S("mclk mA stock",power_order(CamFront,true).mclk_ma);
    S("exposure low",cam_choice(cam,CamExposure).low);S("exposure high",cam_choice(cam,CamExposure).high);S("gain code high",gain_code(&c,cam_choice(cam,CamGain).high));
    S("settle",cam_choice(cam,CamSettle).normal);
    power_on();survey();
    if (cam_run(&state,CamOpIdLinux)) return 1;
    const struct bus *b=&m.bus[1];
    const uint32_t *t=b->timing;
    S("thigh",t[0]>>16);S("tlow",t[0]&0xffff);S("tsu-sto",t[1]>>16);S("tsu-sta",t[1]&0xffff);S("thd-dat",t[2]>>16);S("thd-sta",t[2]&0xffff);
    S("tbuf",t[3]);S("scl-stretch-en",t[4]>>8);S("trdhld",t[4]>>4&15);S("tsp",t[4]&15);
    S("slave",b->load[0][0]>>4);S("id register",id_reg(&c));S("chip id",state.id);
    power_on();survey();
    state.passed=EARLIER(CamOps);
    if (cam_run(&state,CamOpFrame)) return 1;
    S("frame width",m.seen_wm[1]/5*4&~15u);S("frame height",m.seen_wm[0]>>16);
    const uint8_t *const f=m.front_last;                // what the sensor had until it was stopped
    S("orientation",f[0x101]);S("mipi bits",f[0x112]);S("lanes",f[0x114]+1);S("lines of a frame",f[0x340]<<8|f[0x341]);
    S("rx cfg0",m.seen_rx);S("rdi cfg0",m.seen_rdi);S("rdi packing",m.seen_rdi1);S("wm cfg0",m.seen_wm[0]);S("wm cfg2",m.seen_wm[1]);S("wm on",m.seen_wm[2]);
    order_text();
    return 0;
}
static int main_facts(void)
{
    cam=CamMain;
    const struct cam_state c={.sensor=CamMain};
    S("cci base",cam_base[cci(&c)]);S("cci master",master(&c));S("csiphy base",cam_base[phy(&c)]);
    S("rcg cci",rcg_reg(&c,2));S("rcg mclk",rcg_reg(&c,3));S("rcg timer",rcg_reg(&c,5));S("fast timer",rcg_fast(&c,5));
    S("clk cci",clk_reg_of(&c,2));S("clk mclk",clk_reg_of(&c,3));S("clk phy",clk_reg_of(&c,9));S("clk timer",clk_reg_of(&c,10));
    S("hw cci",rcg_hw(&c,2));S("hw mclk",rcg_hw(&c,3));S("hw timer",rcg_hw(&c,5));
    static const char *const rail[RailCount]={"ldoi1","ldoj5","ldoj3","ldoi5","ldoi7"};
    for (unsigned i=0;i<RailCount;i++) {char n[16];snprintf(n,sizeof n,"%s mV",rail[i]);S(n,rail_mv(&c,i));}
    S("sda pin",pin_reg(&c,1)>>12);S("scl pin",pin_reg(&c,2)>>12);S("mclk pin",pin_reg(&c,0)>>12);S("reset pin",pin_reg(&c,3)>>12);
    S("sda cfg",PIN_CFG(3,1,2,0));S("mclk mA linux",power_order(cam,false).mclk_ma);S("mclk mA stock",power_order(cam,true).mclk_ma);
    S("exposure low",cam_choice(cam,CamExposure).low);S("exposure high",cam_choice(cam,CamExposure).high);
    S("gain code high",gain_code(&c,cam_choice(cam,CamGain).high));S("gain code of 4",gain_code(&c,128));S("settle",cam_choice(cam,CamSettle).normal);
    S("motor",MOTOR);S("motor high",cam_choice(cam,CamFocus).high);
    S("trio status",TRIO_STATUS(2));S("cphy header",CsidCphyHeader);S("capture",receiver_capture(&c));S("trouble",RX_TROUBLE);
    // I2C numbers of the second bus, as they are used: offsets, and what each of its bits is.
    S("i2c scl",cci_bus(&c,CciScl));S("i2c misc",cci_bus(&c,CciMisc));S("i2c data",cci_bus(&c,CciData));S("i2c level",cci_bus(&c,CciLevel));
    for (unsigned q=0;q<2;q++) {
        static const char *const what[2][3]={{"i2c exec 0","i2c count 0","i2c load 0"},{"i2c exec 1","i2c count 1","i2c load 1"}};
        S(what[q][0],cci_at(&c,q,CciExec));S(what[q][1],cci_at(&c,q,CciCount));S(what[q][2],cci_at(&c,q,CciLoad));
    }
    S("i2c error",cci_error(&c));S("i2c nack",cci_nack(&c));S("i2c halted",cci_halted(&c));S("i2c read done",cci_done(&c,CCI_READ));S("i2c written",cci_done(&c,CCI_WRITTEN));
    power_on();survey();
    if (cam_run(&state,CamOpIdLinux)) return 1;
    const struct bus *b=&m.bus[1];
    const uint32_t *t=b->timing;
    S("thigh",t[0]>>16);S("tlow",t[0]&0xffff);S("tsu-sto",t[1]>>16);S("tsu-sta",t[1]&0xffff);S("thd-dat",t[2]>>16);S("thd-sta",t[2]&0xffff);
    S("tbuf",t[3]);S("scl-stretch-en",t[4]>>8);S("trdhld",t[4]>>4&15);S("tsp",t[4]&15);
    S("slave",b->load[0][0]>>4);S("id register",id_reg(&c));S("chip id",state.id);
    power_on();survey();
    state.passed=EARLIER(CamOps);
    if (cam_run(&state,CamOpFrame)) return 1;
    S("frame width",m.seen_wm[1]/5*4);S("frame height",m.seen_wm[0]>>16);
    const uint8_t *const f=m.front_last;                // what the sensor had until it was stopped
    S("orientation",f[0x101]);S("mipi bits",f[0x112]);S("lanes",f[0x114]+1);S("lines of a frame",f[0x340]<<8|f[0x341]);
    S("rx cfg0",m.seen_rx);S("rdi cfg0",m.seen_rdi);S("rdi packing",m.seen_rdi1);S("wm cfg0",m.seen_wm[0]);S("wm cfg2",m.seen_wm[1]);S("wm on",m.seen_wm[2]);
    // Every write to CSIPHY1 in its order, with the pauses after it.
    printf("lanes");
    for (unsigned i=0;i<m.lane_writes;i++) {
        printf(" %x=%x",m.lane_log[i].reg,m.lane_log[i].value);
        if (m.lane_log[i].us>1 && i+1<m.lane_writes) printf("+%u",m.lane_log[i].us);
    }
    printf("\n");
    order_text();
    return 0;
}
int main(int argc,char **argv)
{
    if (argc>1 && !strcmp(argv[1],"front")) return front_facts();
    if (argc>1 && !strcmp(argv[1],"main")) return main_facts();
    const struct cam_state back={0};
    S("cci base",cam_base[CamCci]);S("camcc base",cam_base[CamCc]);S("gcc base",cam_base[CamGcc]);S("tlmm base",cam_base[CamTlmm]);
    S("rsc base",cam_base[CamRsc]);S("cmd-db base",cam_base[CamDb]);
    S("gcc ahb",GccAhb);S("gcc xo",GccXo);S("gcc hf_axi",GccAxi);
    S("titan gdscr",cam_base[CamCc]+Titan);S("gdsc clk",GdscClk);
    S("rcg slow_ahb",RcgAhb);S("rcg camnoc_axi",RcgNoc);S("rcg cci_1",RcgCci);S("rcg mclk2",RcgMclk);
    S("clk camnoc_axi",ClkNoc);S("clk cpas_ahb",ClkAhb);S("clk cci_1",ClkCci);S("clk mclk2",ClkMclk);
    S("cci RESET_CMD",CciReset);S("cci QUEUE_START",CciStart);S("cci HALT_REQ",CciHalt);S("cci I2C_Mm_SCL_CTL",CciScl);
    S("cci I2C_Mm_SDA_CTL_0",CciSda0);S("cci I2C_Mm_SDA_CTL_1",CciSda1);S("cci I2C_Mm_SDA_CTL_2",CciSda2);S("cci I2C_Mm_MISC_CTL",CciMisc);
    S("cci I2C_Mm_READ_DATA",CciData);S("cci I2C_Mm_READ_BUF_LEVEL",CciLevel);S("cci I2C_Mm_Qn_EXEC_WORD_CNT",CciExec);
    S("cci I2C_Mm_Qn_CUR_WORD_CNT",CciCount);S("cci I2C_Mm_Qn_LOAD_DATA",CciLoad);S("cci IRQ_GLOBAL_CLEAR_CMD",CciGlobalClear);
    S("cci IRQ_MASK_0",CciMask);S("cci IRQ_CLEAR_0",CciClear);S("cci IRQ_STATUS_0",CciStatus);S("cci IRQ_STATUS_0_I2C_M0_ERROR",cci_error(&back));
    S("tcs offset",TcsIrq);S("tcs span",TcsSpan);S("tcs active",TcsSlots);
    S("tcs wait",TcsWait);S("tcs control",TcsCtl);S("tcs status",TcsIdle);S("tcs enable",TcsEnable);
    S("tcs msgid",TcsCmd);S("tcs addr",TcsAddr);S("tcs data",TcsData);S("tcs cmd status",TcsDone);S("tcs response",TcsAnswer);
    for (unsigned i=0;i<3;i++) {char n[32];snprintf(n,sizeof n,"%s mV",rail_id[i]);S(n,rail_mv(&back,i));}
    S("sda pin",CamPinSda);S("scl pin",CamPinScl);S("mclk pin",CamPinMclk);S("reset pin",CamPinReset);
    S("mclk mA linux",power_order(CamBack,false).mclk_ma);S("mclk mA stock",power_order(CamBack,true).mclk_ma);
    // The bus timings and the slave address as they really arrive at the registers.
    power_on();survey();
    if (cam_run(&state,4)) return 1;
    const uint32_t *t=m.bus[0].timing;
    S("thigh",t[0]>>16);S("tlow",t[0]&0xffff);S("tsu-sto",t[1]>>16);S("tsu-sta",t[1]&0xffff);S("thd-dat",t[2]>>16);S("thd-sta",t[2]&0xffff);
    S("tbuf",t[3]);S("scl-stretch-en",t[4]>>8);S("trdhld",t[4]>>4&15);S("tsp",t[4]&15);
    S("slave",m.bus[0].load[0][0]>>4);S("chip id",state.id);
    // The picture path: blocks, clocks, PLL0, receiver, write engine, SMMU, frame.
    S("csiphy2 base",cam_base[CamPhy]);S("csid-lite0 base",cam_base[CamCsid]);S("ife-lite0 base",cam_base[CamIfe]);S("smmu base",cam_base[CamSmmu]);
    static const struct {const char *name; uint32_t rcg,clk;} more[]={{"cphy_rx",RcgRx,0},{"csi2phytimer",RcgTimer,ClkTimer},{"ife_lite",RcgLite,ClkLite},
        {"ife_lite_csid",RcgCsid,ClkCsid},{"ife_lite_ahb",0,ClkLiteAhb},{"cpas_ife_lite",0,ClkCpasLite},{"ife_lite_cphy_rx",0,ClkRx},{"csiphy2",0,ClkPhy}};
    for (unsigned i=0;i<COUNT(more);i++) {
        char n[40];
        if (more[i].rcg) {snprintf(n,sizeof n,"rcg %s",more[i].name);S(n,more[i].rcg);}
        if (more[i].clk) {snprintf(n,sizeof n,"clk %s",more[i].name);S(n,more[i].clk);}
    }
    S("fast camnoc_axi",rcg_fast(&back,NocRcg));
    for (unsigned i=BaseRcgs;i<RcgCount;i++) for (unsigned k=0;k<COUNT(more);k++) if (more[k].rcg==rcg_reg(&back,i)) printf("fast %s %u\n",more[k].name,rcg_fast(&back,i));
    static const char *const pll_names[CAM_PLL_WORDS]={[1]="OPMODE",[2]="STATE",[3]="STATUS",[4]="L_VAL",[5]="ALPHA_VAL",[6]="USER_CTL",[7]="USER_CTL_U",
        [8]="CONFIG_CTL",[9]="CONFIG_CTL_U",[10]="CONFIG_CTL_U1",[11]="TEST_CTL",[12]="TEST_CTL_U",[13]="TEST_CTL_U1",[14]="TEST_CTL_U2"};
    S("pll0 at OPMODE",PllOpmode);S("pll0 at STATE",PllState);S("pll0 at STATUS",PllStatus);
    for (unsigned i=0;i<COUNT(pll_values);i++) {
        printf("pll0 at %s %u\n",pll_names[pll_values[i].reg/4],pll_values[i].reg);
        printf("pll0 %s %u\n",pll_names[pll_values[i].reg/4],pll_values[i].value);
    }
    S("csid RESET_CFG",CsidResetCfg);S("csid RESET_CMD",CsidResetCmd);S("csid IRQ_CMD",CsidIrqCmd);S("csid REG_UPDATE_CMD",CsidUpdate);
    S("csid TOP_IRQ_STATUS",CsidTopIrq);S("csid TOP_IRQ_MASK",CsidTopMask);S("csid TOP_IRQ_CLEAR",CsidTopClear);S("csid BUF_DONE_IRQ_STATUS",CsidDoneIrq);
    S("csid BUF_DONE_IRQ_MASK",CsidDoneMask);S("csid BUF_DONE_IRQ_CLEAR",CsidDoneClear);S("csid CSI2_RX_IRQ_STATUS",CsidRxIrq);S("csid CSI2_RX_IRQ_MASK",CsidRxMask);
    S("csid CSI2_RX_IRQ_CLEAR",CsidRxClear);S("csid CSI2_RDI_IRQ_STATUS",Rdi0Irq);S("csid CSI2_RDI_IRQ_MASK",Rdi0Mask);S("csid CSI2_RDI_IRQ_CLEAR",Rdi0Clear);
    S("csid CSI2_RX_CFG0",CsidRxCfg0);S("csid CSI2_RX_CFG1",CsidRxCfg1);S("csid CSI2_RX_CAPTURE_CTRL",CsidCapture);S("csid CSI2_RX_TOTAL_PKTS_RCVD",CsidPackets);
    S("csid CSI2_RX_STATS_ECC",CsidEcc);S("csid CSI2_RX_CRC_ERRORS",CsidCrc);S("csid RDI_CFG0",Rdi0Cfg0);S("csid RDI_CTRL",Rdi0Ctrl);S("csid RDI_CFG1",Rdi0Cfg1);
    S("csid RDI_FRM_DROP_PERIOD",Rdi0DropPeriod);S("csid RDI_IRQ_SUBSAMPLE_PATTERN",Rdi0IrqPattern);S("csid RDI_IRQ_SUBSAMPLE_PERIOD",Rdi0IrqPeriod);
    S("csid short packet",CsidShortPacket);S("csid long packet",CsidLongPacket);S("csid done bit",__builtin_ctz(DONE_RDI0));
    S("wm TOP_IRQn_STATUS",IfeTopIrq);S("wm TOP_IRQn_MASK",IfeTopMask);S("wm BUS_IRQn_MASK",IfeBusMask);S("wm BUS_IRQn_STATUS",IfeBusIrq);
    S("wm BUS_WR_VIOLATION_STATUS",IfeViolation);S("wm BUS_WR_OVERFLOW_STATUS",IfeOverflow);S("wm BUS_WR_IMAGE_VIOLATION_STATUS",IfeImage);
    S("wm BUS_WRITE_CLIENT_CFG",WmCfg);S("wm BUS_IMAGE_ADDR",WmAddress);S("wm BUS_FRAME_INCR",WmIncrement);S("wm BUS_IMAGE_CFG0",WmImage0);
    S("wm BUS_IMAGE_CFG1",WmImage1);S("wm BUS_IMAGE_CFG2",WmImage2);S("wm BUS_PACKER_CFG",WmPacker);S("wm BUS_IRQ_SUBSAMPLE_PERIOD",WmIrqPeriod);
    S("wm BUS_IRQ_SUBSAMPLE_PATTERN",WmIrqPattern);S("wm BUS_FRAMEDROP_PERIOD",WmDropPeriod);S("wm BUS_FRAMEDROP_PATTERN",WmDropPattern);
    S("wm BUS_MMU_PREFETCH_CFG",WmPrefetch);S("wm BUS_ADDR_STATUS0",WmAt);
    S("smmu streams",CAM_STREAMS);S("smmu mask",CAM_STREAM_MASK);S("smmu cr0",CAM_SMMU_CR0);S("smmu cr0 mask",CAM_SMMU_CR0_MASK);
    S("smmu tcr2",TCR2_VALUE);S("smmu tcr",TCR_VALUE);S("smmu mair0",MAIR_VALUE);S("smmu sctlr",SCTLR_VALUE);S("smmu cbar",CB_STAGE1);S("smmu fault route",S2CR_FAULT);
    S("frame width",cam_shape(CamBack).width);S("frame height",cam_shape(CamBack).height);S("raw10 type",RAW10);S("settle",cam_choice(CamBack,CamSettle).normal);
    // What the receiver really gets, from a run on the model.
    power_on();survey();
    state.passed=EARLIER(CamOps);
    if (cam_run(&state,CamOpFrame)) return 1;
    S("rx cfg0",m.seen_rx);S("rdi cfg0",m.seen_rdi);S("rdi packing",m.seen_rdi1);
    S("wm cfg0",m.seen_wm[0]);S("wm cfg2",m.seen_wm[1]);S("wm on",m.seen_wm[2]);
    printf("list data");
    for (unsigned i=0;i<COUNT(phy_data);i++) printf(" %x=%x",phy_data[i].reg,phy_data[i].value);
    printf("\nlist clock");
    for (unsigned i=0;i<COUNT(phy_clock);i++) printf(" %x=%x",phy_clock[i].reg,phy_clock[i].value);
    printf("\n");
    S("sda cfg",PIN_CFG(3,1,2,0));S("gdsc waits",(GDSC_FIRMWARE>>12)&0xfff);
    order_text();
    return 0;
}
