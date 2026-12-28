// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "model.c"

static unsigned runs;
static unsigned with_focus;                    // a position for the main camera's motor in every attempt
// The report must match the hardware: what is called back is back, and anything that is not back is named.
static void honest(const struct model *was)
{
    const struct cam_item_state *s=state.item;
#define ITEM(n,same) do { \
        const bool is_same=(same); \
        if (s[n].end==CamRestored) CHECK(is_same,"%s is called back but is not",item_name(&state,n)); \
        if (!is_same && s[n].end!=CamRaised) CHECK(s[n].end==CamLost && state.spent,"%s is not back and not reported",item_name(&state,n)); \
        if (s[n].touched) CHECK(s[n].end!=CamUntouched,"%s has no verdict",item_name(&state,n)); \
    } while (0)
    ITEM(CamItemMxc,m.mxc==was->mxc);
    if (s[CamItemMxc].end==CamRaised) CHECK(m.mxc==3,"mxc is called raised");
    ITEM(CamItemGccAxi,!((m.gcc[2]^was->gcc[2])&1));
    ITEM(CamItemGdscClk,!((m.gdsc_clk^was->gdsc_clk)&1));
    ITEM(CamItemTitan,!((m.titan^was->titan)&GDSC_MASK));
    ITEM(CamItemPll0,!((m.pll[0]^was->pll[0])&5) && m.pll[1]==was->pll[1] && !((m.pll[6]^was->pll[6])&7));
    for (unsigned i=CamItemPhy;i<=CamItemEngine;i++) if (s[i].touched) CHECK(s[i].end==CamLost || !domain(),"%s has power",item_name(&state,i));
    // Nobody else's part of the SMMU was touched, and ours is as empty as before.
    const bool smmu_same=!memcmp(m.smr,was->smr,sizeof m.smr) && !memcmp(m.s2cr,was->s2cr,sizeof m.s2cr);
    if (s[CamItemRoute].touched) ITEM(CamItemRoute,smmu_same && !m.sctlr[state.pipe.bank]);
    else CHECK(smmu_same,"SMMU groups changed without a word");
    for (unsigned i=0;i<128;i++) if (!s[CamItemRoute].touched || i!=state.pipe.bank)
        CHECK(m.cbar[i]==was->cbar[i] && m.cba2r[i]==was->cba2r[i] && m.sctlr[i]==was->sctlr[i] && !memcmp(m.ttbr[i],was->ttbr[i],16),"SMMU bank %u changed",i);
    CHECK(!m.route_leased,"SMMU lease kept");
    for (unsigned i=0;i<CAM_SLOTS;i++) CHECK(!rings[cam].held[i],"slot %u still held",i);
    CHECK(state.spent || !domain() || !s[CamItemTitan].touched,"power left on");
    for (unsigned k=0;k<8;k++) {const unsigned i=P->rcg[k];ITEM(CamItemRcgAhb+k,m.cfg[i]==was->cfg[i] && !(m.cmd[i]&0xf3) && m.live[i]==was->live[i]);}
    for (unsigned k=0;k<11;k++) {const unsigned i=P->clk[k];ITEM(CamItemClkNoc+k,!((m.cbcr[i]^was->cbcr[i])&(CBCR_OFF|1u)));}
    for (unsigned k=0;k<4;k++) {const unsigned i=P->pin[k];ITEM(CamItemPinMclk+k,m.pin[i][0]==was->pin[i][0] && !((m.pin[i][1]^was->pin[i][1])&2));}
    for (unsigned k=0;k<P->rails;k++) {const unsigned i=P->rail[k];ITEM(CamItemRailCore+k,m.rail[i].on==was->rail[i].on);}
    if (cam!=CamMain) CHECK(!s[CamItemRailCustom].touched && !s[CamItemRailCustom].known && !s[CamItemRailFocus].touched && !s[CamItemRailFocus].known,"rails of the main camera");
    // Nothing of the other cameras has moved.
    for (unsigned n=0;n<CamSensors;n++) if (n!=cam) {
        const struct part *const o=&parts[n];
        for (unsigned k=0;k<8;k++) if (!has(P->rcg,8,o->rcg[k])) CHECK(m.cfg[o->rcg[k]]==was->cfg[o->rcg[k]] && m.cmd[o->rcg[k]]==was->cmd[o->rcg[k]],"source %u",o->rcg[k]);
        for (unsigned k=0;k<11;k++) if (!has(P->clk,11,o->clk[k])) CHECK(m.cbcr[o->clk[k]]==was->cbcr[o->clk[k]],"clock %u",o->clk[k]);
        for (unsigned k=0;k<4;k++) CHECK(!memcmp(m.pin[o->pin[k]],was->pin[o->pin[k]],8),"pin %u",o->pin[k]);
        for (unsigned k=0;k<o->rails;k++) if (!has(P->rail,P->rails,o->rail[k])) CHECK(!memcmp(&m.rail[o->rail[k]],&was->rail[o->rail[k]],sizeof(struct vrm)),"rail %u",o->rail[k]);
    }
#undef ITEM
    CHECK(m.mmcx==was->mmcx,"mmcx changed");
    CHECK(m.mxc>=was->mxc,"mxc was lowered");
    CHECK(!m.leased,"lease kept");
    for (unsigned i=0;i<3;i++) if (!(state.tcs_lost&(1u<<i)))
        CHECK(!m.tcs[i].busy && !m.tcs[i].ctl && !m.tcs[i].enable && m.tcs[i].wait==was->tcs[i].wait && !memcmp(m.tcs[i].cmd,was->tcs[i].cmd,12),"slot %u is not as found",i);
    if (!state.tcs_lost) CHECK(m.irq==was->irq && !m.pending,"interrupt mask %x pending %x",m.irq,m.pending);
    CHECK(!state.running && !state.lowering,"still running");
}
static bool trouble(void) {return state.up.why || state.spent || (state.op>=CamOpLook && state.down_faults);}
static int attempt(unsigned op,enum fault f,unsigned at,unsigned count)
{
    power_on();
    survey();
    if (with_focus) cam_set(cam,CamFocus,with_focus);
    state.passed=EARLIER(op);                           // the way there is a test of its own
    set_fault(f,at,count);
    const struct model was=m;
    m.used=0;
    const uint64_t start=m.ns;
    const int rc=cam_run(&state,op);
    runs++;
    CHECK(m.ns-start<9000000000ull,"took %llu ms",(unsigned long long)(m.ns-start)/1000000);
    honest(&was);
    CHECK(!rc==!trouble(),"rc=%d",rc);
    if (rc) CHECK(state.up.why ? state.up.phase!=NULL : state.spent || state.down.why,"no reason given");
    CHECK(!rc==!!(state.passed&1u<<op),"passed=%x after rc=%d",state.passed,rc);
    static char text[16384];
    CHECK(cam_detail(&state,text,sizeof text)<sizeof text-1,"detail is cut");
    CHECK(cam_summary(&state,text,sizeof text)<sizeof text-1,"summary is cut");
    CHECK(!rc==!!strstr(text,"result=ok") && state.spent==!!strstr(text,"LOCKED"),"%s",text);
    for (unsigned i=0;i<CamItems;i++) if (state.item[i].end==CamLost) CHECK(strstr(text,"INCOMPLETE") && strstr(text,item_name(&state,i)),"%s",text);
    if (state.spent) CHECK(cam_run(&state,1)==ENXIO,"goes on after a loss");
    return rc;
}

static void pins_only(void)
{
    // Every word of the pin block, by brute force: twelve pins with two registers each, nothing else, and four for each camera.
    unsigned found=0,mine[CamSensors]={0};
    for (uint32_t off=0;off<0x400000;off+=4) for (int write=0;write<2;write++) if (cam_allowed(CamTlmm,off,write)) {
        const unsigned pin=off>>12;
        CHECK(pin==102 || pin==114 || pin==115 || pin==117 || pin==105 || pin==110 || pin==111 || pin==118 ||
              pin==101 || pin==112 || pin==113 || pin==24,"GPIO %u is on the list",pin);
        CHECK((off&0xfff)<=4,"GPIO %u register %x",pin,off&0xfff);
        found++;
        for (unsigned s=0;s<CamSensors;s++) {const struct cam_state c={.sensor=s};mine[s]+=ours(&c,CamTlmm,off,write);}
    }
    CHECK(found==48 && mine[0]==16 && mine[1]==16 && mine[2]==16,"%u pin accesses on the list, %u, %u and %u",found,mine[0],mine[1],mine[2]);
    // No register that is only one camera's is open to another: buses, lanes, and the clocks and pins by the model's own list.
    static const uint8_t blocks[CamSensors][2]={{CamCci,CamPhy},{CamCci0,CamPhy5},{CamCci0,CamPhy1}};
    for (unsigned s=0;s<CamSensors;s++) for (uint32_t off=0;off<0x20000;off+=4) for (int write=0;write<2;write++) for (unsigned o=0;o<CamSensors;o++) if (o!=s) {
        const struct cam_state c={.sensor=s};
        for (unsigned k=0;k<2;k++) if (blocks[o][k]!=blocks[s][k]) CHECK(!ours(&c,blocks[o][k],off,write),"camera %u, register %x of camera %u",s,off,o);
        // The front and the main camera share a block, not a bus.
        const bool first=(off>=0x100 && off<0x200) || (off>=0x300 && off<0x500),second=(off>=0x200 && off<0x300) || (off>=0x500 && off<0x700);
        if ((s==CamFront && second) || (s==CamMain && first)) CHECK(!ours(&c,CamCci0,off,write),"camera %u, register %x of the other bus",s,off);
        if (off==0x22c && s!=CamMain) CHECK(!ours(&c,CamCsid,off,write),"camera %u, the C-PHY header",s);
        for (unsigned k=0;k<8;k++) if (!has(parts[s].rcg,8,parts[o].rcg[k]) && (off==rcg_at[parts[o].rcg[k]] || off==rcg_at[parts[o].rcg[k]]+4)) CHECK(!ours(&c,CamCc,off,write),"camera %u, clock source %x",s,off);
        for (unsigned k=0;k<11;k++) if (!has(parts[s].clk,11,parts[o].clk[k]) && off==clk_at[parts[o].clk[k]]) CHECK(!ours(&c,CamCc,off,write),"camera %u, clock %x",s,off);
    }
    // No mapped page of any block, and no listed register of any block, reaches a forbidden pin.
    static const uint64_t no[2][2]={{0x0f11c000,0x0f120000},{0x0f124000,0x0f128000}};
    for (unsigned n=0;n<2;n++) {
        for (unsigned i=0;i<CAM_PAGES;i++)
            CHECK(cam_pages[i].pa+cam_pages[i].bytes<=no[n][0] || cam_pages[i].pa>=no[n][1],"page %u covers forbidden pins",i);
        for (unsigned i=0;i<sizeof registers/sizeof *registers;i++) {
            CHECK(registers[i].window!=CamSmmu,"the SMMU has its own list");
            const uint64_t first=cam_base[registers[i].window]+registers[i].first,last=cam_base[registers[i].window]+registers[i].last+3;
            CHECK(last<no[n][0] || first>=no[n][1],"register range %u reaches forbidden pins",i);
        }
    }
    // Only active voting slots, and read-only registers stay read-only.
    for (uint32_t off=TcsIrq+3*TcsSpan;off<0x10000;off+=4) CHECK(!cam_allowed(CamRsc,off,false),"rsc %x",off);
    for (uint32_t off=0;off<0x20000;off+=4) CHECK(!cam_allowed(CamDb,off,true),"cmd-db %x",off);
    CHECK(!cam_allowed(CamGcc,GccAhb,true) && !cam_allowed(CamGcc,GccXo,true),"bus clocks are writable");
    for (unsigned w=CamWindows;w<300;w++) CHECK(!cam_allowed(w,0,false),"window %u",w);
    puts("ok pins: GPIO 102, 114, 115, 117 only for the back, 105, 110, 111, 118 for the front, 101, 112, 113, 24 for the main camera, no page or register near 28-31 or 36-39");
}
static void votes_only(void)
{
    // The vote door with every value: exact stock voltages, on/off, HPM, and MXC up to low_svs. MMCX never.
    power_on();
    survey();
    unsigned allowed=0;
    for (unsigned v=0;v<CamVotes;v++) for (uint32_t field=0;field<=12;field+=4) for (uint32_t value=0;value<4096;value++) {
        struct cam_state c=state;
        const uint32_t mxc=m.mxc;
        // The model checks what arrives. Enabling is its own test, so satisfy its conditions here.
        for (unsigned i=0;i<Rails;i++) m.rail[i].mv=rail_volts[i];
        m.pin[P->pin[3]][0]=0x200;m.pin[P->pin[3]][1]=0;
        if (vote_write(&c,v,field,value)) {
            allowed++;
            CHECK(v!=CamVoteMmcx,"mmcx");
        }
        m.mxc=mxc;
    }
    CHECK(allowed==1u+P->rails*4u,"%u votes are possible",allowed);
    // A higher MXC vote from someone else is never touched, neither by the door nor by a whole run.
    for (uint32_t high=3;high<7;high++) {
        power_on();
        m.mxc=high;
        survey();
        for (uint32_t value=0;value<16;value++) {
            struct cam_state c=state;
            CHECK(!vote_write(&c,CamVoteMxc,0,value),"mxc %u -> %u",high,value);
        }
        for (unsigned op=4;op<=5;op++)
            CHECK(!cam_run(&state,op) && m.mxc==high && !state.item[CamItemMxc].touched && state.item[CamItemMxc].end==CamUntouched,"mxc was %u, is %u",high,m.mxc);
    }
    printf("ok votes: %u possible writes: mxc low_svs, and per rail its stock mV, on, off, HPM (",allowed);
    for (unsigned k=0;k<P->rails;k++) printf("%s%s %u",k ? ", " : "",rail_id[P->rail[k]],rail_volts[P->rail[k]]);
    puts(")");
}
static void surveys(void)
{
    // Surveys change nothing at all. 1 and 2 only read, 3 sends read requests.
    power_on();
    state=(struct cam_state){.sensor=cam};
    CHECK(cam_run(&state,2)==EAGAIN && cam_run(&state,3)==EAGAIN && cam_run(&state,4)==EAGAIN && cam_run(&state,5)==EAGAIN,"order of operations");
    for (unsigned op=6;op<=10;op++) CHECK(cam_run(&state,op)==EAGAIN,"order of operations");
    CHECK(cam_run(&state,0)==EINVAL && cam_run(&state,11)==EINVAL && cam_run(&state,~0u)==EINVAL,"unknown operation");
    CHECK(!m.accesses,"refused operations touched the hardware");
    for (unsigned op=1;op<=3;op++) {
        const struct model was=m;
        CHECK(!cam_run(&state,op),"survey %u",op);
        struct model now=m;
        if (op<3) CHECK(now.leases==was.leases,"survey %u used the voting block",op);
        now.accesses=was.accesses;now.stops=was.stops;now.leases=was.leases;now.ns=was.ns;now.said=was.said;
        for (unsigned i=0;i<3;i++) {now.tcs[i].done=was.tcs[i].done;now.tcs[i].answer=was.tcs[i].answer;now.tcs[i].ready=was.tcs[i].ready;}
        CHECK(!memcmp(&now,&was,sizeof now),"survey %u changed something",op);
        for (unsigned i=0;i<CamItems;i++) CHECK(!state.item[i].touched,"survey touched %s",item_name(&state,i));
    }
    CHECK(state.mxc_target==3 && state.mmcx==4 && state.address[CamVoteIo]==0x41200 && state.address[CamVoteCore]==0x41000u+0x100*P->rail[0] && state.address[CamVoteAnalog]==0x41000u+0x100*P->rail[1],"survey values");
    puts("ok surveys: 1, 2 and 3 in order only, and they leave every register as found");
}
static bool first_steps(unsigned item)      // what the chip ID needs
{
    if (item==CamItemRailFocus || (item==CamItemRailCustom && cam!=CamMain)) return false;
    return !(item>=CamItemPll0 && item<=CamItemRoute) && !(item>=CamItemRcgRx && item<=CamItemRcgCsid) && !(item>=CamItemClkLiteAhb && item<=CamItemClkTimer);
}
static void good(unsigned op,const char *want)
{
    CHECK(!attempt(op,None,0,0),"chip ID");
    CHECK(state.id==P->id && state.id_read && !state.down_faults && state.down_passes==1,"id=%x",state.id);
    CHECK(m.mxc==3 && state.item[CamItemMxc].end==CamRaised,"mxc");
    for (unsigned i=0;i<CamItems;i++) if (first_steps(i)) CHECK(state.item[i].touched && (i==CamItemMxc || state.item[i].end==CamRestored),"%s",item_name(&state,i));
        else CHECK(!state.item[i].touched,"%s",item_name(&state,i));
    if (strcmp(m.log,want)) {printf("FAIL order of %u\n got  %s\n want %s\n",op,m.log,want);exit(1);}
    printf("ok op %u: %s\n   %u accesses, %u votes, %llu ms\n",op,m.log,m.accesses,m.leases,(unsigned long long)m.ns/1000000);
    // A pin that was an input with its output latch set gets that latch back, and never drives reset high on the way.
    power_on();
    m.pin[P->pin[3]][1]=2;
    survey();
    CHECK(!cam_run(&state,op) && m.pin[P->pin[3]][1]==2 && m.pin[P->pin[3]][0]==1 && !m.reset_at,"output latch of the reset pin");
    // Again in the same boot: MXC is up already and is not voted a second time.
    const struct model was=m;
    CHECK(!cam_run(&state,op) && state.id==P->id && !state.item[CamItemMxc].touched && m.mxc==was.mxc,"second run");
}
static void failures(void)
{
    static const struct {enum fault f; unsigned places; bool survey, sensor;} list[]={
        {TitanStuckOff,1,0,0},{TitanStuckOn,1,0,0},{ClockStuckOff,4,0,0},{ClockStuckOn,4,0,0},{SourceNoStart,4,0,0},{SourceNoSwitch,4,0,0},
        {VoltIgnored,4,0,1},{OnIgnored,4,0,1},{OffIgnored,4,0,1},{MxcIgnored,1,0,0},{CciDead,1,0,1},{CciNoReset,2,0,1},{CciSilent,2,0,1},{CciNack,2,0,1},
        {CciBusError,2,0,1},{CciShort,1,0,1},{WrongId,1,0,1},{GccOff,1,1,0},{XoOff,1,1,0},{NoMap,1,1,0},{TitanWasOn,1,1,0},{SourceNotXo,8,1,0},{RailWasOn,5,1,0},
        {PinInUse,4,1,0},{NoResource,1,1,0},{ClockWasOn,11,1,0}};
    for (unsigned op=4;op<=10;op++) for (unsigned i=0;i<sizeof list/sizeof *list;i++) for (unsigned at=0;at<list[i].places;at++) for (unsigned count=0;count<2;count++) {
        if (op>=CamOpLook && op<CamOpStream && (list[i].sensor || (list[i].f==ClockStuckOff && at==3) || (cam && list[i].f==SourceNoStart && at==3))) continue;   // no sensor in these
        if (list[i].f==ClockWasOn && at>=BaseClocks && op<CamOpLook) continue;
        if (list[i].f==SourceNotXo && at>=BaseRcgs && op<CamOpLook) continue;
        if (list[i].f==RailWasOn && at>=P->rails) continue;
        if ((list[i].f==VoltIgnored || list[i].f==OnIgnored || list[i].f==OffIgnored) && at>=P->feeds) continue;
        const int rc=attempt(op,list[i].f,at,count);
        const bool down_only=list[i].f==ClockStuckOn || list[i].f==OffIgnored || list[i].f==TitanStuckOn || (list[i].f==CciNoReset && at==1) ||
            (list[i].f==SourceNoSwitch && (!at || (cam && at==3))) || (list[i].f==SourceNoStart && !at);     // MCLK5's and MCLK1's setting is there from the start
        if (!down_only) CHECK(rc && state.up.why,"%s went unnoticed",fault_name[list[i].f]);
        if (list[i].survey) for (unsigned n=0;n<CamItems;n++) CHECK(!state.item[n].touched,"%s: %s touched",fault_name[list[i].f],item_name(&state,n));
        if (!count && op==4) printf("   %-16s %u: rc=%d %s%s%s%s\n",fault_name[list[i].f],at,rc,state.up.why ? state.up.phase : "-",state.up.why ? ": " : "",
            state.up.why ? state.up.why : "",state.spent ? "  [locked, not back is reported]" : "");
    }
    puts("ok failures: each named fault, for good and once, in both orders");
}
static void sweep(enum fault f,const char *name,unsigned limit)
{
    // The fault at the 1st, 2nd, 3rd... event of a whole run, once and for good.
    for (unsigned op=4;op<=10;op++) for (unsigned count=0;count<2;count++) {
        unsigned at=0,locked=0,stopped=0,places=0;
        // The way up of the sensor alone is hundreds of equal writes. There, not every single one is tried in every run.
        const unsigned stride=f==Access && op>=8 ? (getenv("FULL") ? 1 : op==8 ? (cam==CamMain ? 11 : 5) : cam==CamMain ? 97 : cam ? 29 : 13) : 1;
        for (;;at+=stride,places++) {
            const int rc=attempt(op,f,at,count);
            if (m.hits<=at) break;              // past the end of the run
            CHECK(at<limit,"endless");
            stopped+=state.up.why!=NULL;
            locked+=state.spent;
            if (f==Stop) CHECK(rc && !state.spent && !state.down_faults,"a stop must end clean");
            if (f==Access && count) for (unsigned n=0;n<CamItems;n++)
                CHECK(state.item[n].end!=CamLost,"one fault at access %u left %s behind",at,item_name(&state,n));
        }
        printf("   %-8s op %2u %s: %u places of %u, %u stopped on the way up, %u locked\n",name,op,count ? "once    " : "for good",places,at,stopped,locked);
    }
}
#include "pictures.c"
int main(int argc,char **argv)
{
    setvbuf(stdout,NULL,_IOLBF,0);
    const char *only=argc>1 ? argv[1] : "all";         // "back", "front", "main", "pair" (what they do to each other), or all
    const char *half=argc>2 ? argv[2] : "";            // "quick": without the faults at every place, "still": without the focus motor, "motor": only with it
    pins_only();
    smmu_door();
    for (cam=0;cam<CamSensors;cam++) {
        if (strcmp(only,"all") && strcmp(only,part_name[cam])) continue;
        printf("-- %s camera\n",part_name[cam]);
        tables();
        options();
        surveys();
        votes_only();
        if (cam==CamMain) {
            good(4,"ldoi5+ ldoj5+ ldoi1+ ldoj3+ bus-pins mclk-pin reset+ mclk+ address id reset- mclk- ldoj3- ldoi1- ldoj5- ldoi5- mclk-pin-back bus-pins-back");
            good(5,"mclk-pin ldoi5+ ldoj5+ ldoi1+ ldoj3+ reset+ mclk+ bus-pins address id reset- mclk- ldoj3- ldoi1- ldoj5- ldoi5- mclk-pin-back bus-pins-back");
        } else if (cam) {
            good(4,"ldoi3+ ldoj1+ ldoj3+ bus-pins mclk-pin mclk+ reset+ address id mclk- reset- ldoj3- ldoj1- ldoi3- mclk-pin-back bus-pins-back");
            good(5,"mclk-pin ldoi3+ ldoj1+ ldoj3+ mclk+ reset+ bus-pins address id mclk- reset- ldoj3- ldoj1- ldoi3- mclk-pin-back bus-pins-back");
        } else {
            good(4,"ldoi2+ ldoi6+ ldoj3+ bus-pins mclk-pin mclk+ reset+ address id reset- mclk- ldoj3- ldoi6- ldoi2- mclk-pin-back bus-pins-back");
            good(5,"mclk-pin ldoj3+ ldoi2+ ldoi6+ reset+ mclk+ bus-pins address id mclk- reset- ldoi6- ldoi2- ldoj3- mclk-pin-back bus-pins-back");
        }
        order_of_operations();
        looking();
        one();
        streams();
        if (cam==CamMain) focus();
        failures();
        picture_failures();
        if (!strcmp(half,"quick")) continue;
        if (strcmp(half,"motor")) {
        sweep(Access,"access",60000);
        sweep(Stop,"stop",400);
        sweep(LeaseGone,"lease",500);
        sweep(TcsNeverDone,"vote",500);
        sweep(TcsBusy,"busy",5000);
        sweep(RouteLeaseGone,"smmu",50);
        sweep(PinIgnored,"pin",100);
        }
        if (cam!=CamMain || !strcmp(half,"still")) continue;
        with_focus=500;                                 // everything once more with the motor on, where that makes a difference
        puts("   with the focus motor:");
        sweep(Access,"access",60000);
        sweep(Stop,"stop",400);
        sweep(LeaseGone,"lease",500);
        sweep(TcsNeverDone,"vote",500);
        sweep(CciNack,"nack",3000);
        with_focus=0;
    }
    if (!strcmp(only,"all") || !strcmp(only,"pair")) all_cameras();
    printf("ok sweeps: %u complete runs, every verdict matches the model\n",runs);
    return 0;
}
