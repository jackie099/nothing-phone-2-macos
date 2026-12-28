// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included by test.c: the operations of the picture path.
static void expect_log(const char *middle,const char *end)
{
    char want[1024];
    snprintf(want,sizeof want,"%s%s%s%s",P->on,middle,P->off,end);
    if (strcmp(m.log,want)) {printf("FAIL order of %u\n got  %s\n want %s\n",state.op,m.log,want);exit(1);}
}
static void all_back(void)
{
    CHECK(!state.down_faults && !state.spent && state.down_passes==1,"trouble");
    for (unsigned i=0;i<CamItems;i++) if (state.item[i].touched) CHECK(state.item[i].end==CamRestored || i==CamItemMxc,"%s",item_name(&state,i));
    for (unsigned i=PllL/4;i<CAM_PLL_WORDS;i++) CHECK(m.pll[i]==state.pipe.pll_before[i],"PLL0 word %u is %x",i,m.pll[i]);
    const unsigned b=state.pipe.bank;
    if (state.item[CamItemRoute].touched) CHECK(!m.ttbr[b][0] && !m.ttbr[b][1] && !m.sctlr[b] && !m.fsr[b],"something is left in bank %u",b);
}
static void show(void) {char text[2048];cam_summary(&state,text,sizeof text);printf("   %s\n",text);}
static void order_of_operations(void)
{
    power_on();
    state=(struct cam_state){.sensor=cam};
    for (unsigned op=1;op<=10;op++) {
        if (op==CamOpIdStock) continue;                 // not on the way
        for (unsigned later=op+1;later<=10;later++) if (later!=CamOpIdStock && !(op<CamOpIdLinux && later<=op)) {
            const unsigned before=m.accesses;
            CHECK(cam_run(&state,later)==EAGAIN && m.accesses==before,"%u ran before %u",later,op);
        }
        if (op==CamOpFrame) {
            cam_set(cam,CamPattern,0);
            CHECK(cam_run(&state,op)==EAGAIN,"the first frame may be a real picture");
            cam_set(cam,CamPattern,2);
        }
        CHECK(!cam_run(&state,op),"operation %u",op);
    }
    CHECK(state.passed==(EARLIER(11)&~(1u<<CamOpIdStock)),"passed=%x",state.passed);
    cam_set(cam,CamPattern,0);
    CHECK(!cam_run(&state,CamOpFrame),"a real picture after the test pattern");
    // A failure takes the permission for what follows away.
    set_fault(Stop,3,1);
    CHECK(cam_run(&state,CamOpStream)==EIO && !(state.passed&1u<<CamOpStream),"passed=%x",state.passed);
    set_fault(None,0,0);
    CHECK(cam_run(&state,CamOpFrame)==EAGAIN,"after a failed stream");
    puts("ok order: each of 6 to 10 only after the ones before it, the first frame only as a test pattern");
}
static void looking(void)
{
    // 6 writes to nothing but the clocks and the power switch. The blocks themselves are only read.
    CHECK(!attempt(CamOpLook,None,0,0),"look");
    all_back();
    CHECK(state.pipe.looked && state.pipe.csid_version==0x30000000 && state.pipe.slot==106 && state.pipe.bank==8 && !m.ttbr[8][0],"slot %u bank %u",state.pipe.slot,state.pipe.bank);
    CHECK(!state.item[CamItemPll0].touched && !state.item[CamItemPhy].touched && !state.item[CamItemCsid].touched && !state.item[CamItemEngine].touched && !state.item[CamItemRoute].touched,"touched");
    for (unsigned i=0;i<sizeof m.csid/4;i++) CHECK(!m.csid[i],"csid %x",4*i);
    for (unsigned i=0;i<sizeof m.phy[0]/4;i++) CHECK(!m.phy[0][i] && !m.phy[1][i] && !m.phy[2][i],"phy %x",4*i);
    for (unsigned i=0;i<sizeof m.ife/4;i++) CHECK(!m.ife[i],"ife %x",4*i);
    CHECK(!claimed_slot() && !claimed_bank(),"look keeps a claim");
    show();
    CHECK(!attempt(CamOpPll,None,0,0),"pll");
    all_back();
    CHECK(state.pipe.pll_us>=30 && state.pipe.pll_us<60 && !state.pipe.pll_set && !state.pipe.pll_back && !m.log[0],"pll %u us, log %s",state.pipe.pll_us,m.log);
    show();
    CHECK(!attempt(CamOpStream,None,0,0),"stream");
    all_back();
    expect_log("stream+ stream- ","");
    CHECK(state.pipe.packets>=P->height*8 && state.pipe.packets<=P->height*10 && !state.pipe.crc && state.pipe.sensor_writes==(cam==CamMain ? 724+166+1+3+2 : cam ? 238+72+1+3+2 : 30+277+19) && !m.engine_frames && !m.our_bank,
          "packets=%u writes=%u",state.pipe.packets,state.pipe.sensor_writes);
    CHECK(state.pipe.sensor_size[0]==P->width && state.pipe.sensor_size[1]==P->height && state.pipe.sensor_order==(cam ? 0 : 3) && state.pipe.phy_version==0x24232221,"sensor");
    CHECK(line_header(&state)==(0x2b0000|P->line),"header %x",line_header(&state));
    show();
    puts("ok look, PLL0, count: read only; off again with its old words; packets without a byte to memory");
}
// The frame as this side sees it, against what the sensor sent.
static void check_lines(unsigned slot,unsigned pattern,uint64_t frame,unsigned apart)
{
    // What is handed out begins with a green pixel in all: the first line of the front and the main camera is left out.
    const uint8_t *b=cam_frame_data(cam,slot);
    const unsigned skip=cam ? 1 : 0;
    for (unsigned y=0;y<P->height-2*skip;y+=y%97 ? 1 : 5) for (unsigned x=0;x<P->width;x+=7) {
        const uint8_t *q=b+y*apart+x/4*5;
        const unsigned v=(unsigned)q[x%4]<<2|(q[4]>>x%4*2&3);
        CHECK(v==pixel(pattern,x,y+skip,frame),"slot %u pixel %u,%u is %u",slot,x,y,v);
    }
}
static void check_picture(unsigned slot,unsigned pattern,uint64_t frame) {check_lines(slot,pattern,frame,P->stride);}
static void one(void)
{
    for (unsigned by_frame=0;by_frame<2;by_frame++) for (unsigned pattern=0;pattern<3;pattern+=2) {
        power_on();
        survey();
        state.passed=EARLIER(CamOps);
        cam_set(cam,CamByFrame,by_frame);cam_set(cam,CamPattern,pattern);
        const struct model was=m;
        m.used=0;
        CHECK(!cam_run(&state,CamOpFrame),"frame");
        honest(&was);
        all_back();
        expect_log("route+ engine+ stream+ stream- engine- "," route-");
        const struct cam_pipe *p=&state.pipe;
        CHECK(p->frames==1 && m.engine_frames==1 && p->leaves==PIECES && !p->partial && !p->faults && !p->no_done && !m.fsr[p->bank],"frames=%u leaves=%u",p->frames,p->leaves);
        CHECK(p->bank==8 && p->slot==106 && p->parked,"slot %u bank %u",p->slot,p->bank);
        struct cam_frame_header h;
        unsigned slot;
        CHECK(cam_frame_hold(cam,&slot,&h) && !slot && h.sequence==1 && h.pattern==pattern && h.by_frame==by_frame && h.leaves==h.frame_bytes/4096 && h.sensor==cam,"header");
        if (cam==CamMain) CHECK(h.width==4096 && h.height==3070 && h.stride==5120 && h.bayer==0 && h.frame_bytes==5120*3070,"main header");
        else if (cam) CHECK(h.width==3280 && h.height==2462 && h.stride==4112 && h.bayer==0 && h.frame_bytes==4112*2462,"front header");
        else CHECK(h.width==2032 && h.height==1536 && h.stride==2544 && h.bayer==1 && h.frame_bytes==2544*1536,"back header");
        check_picture(slot,pattern,1);                  // the model counts a frame when it begins
        const char *dir=getenv("FRAMES");               // to look at them: the same bytes as kern.pong_camera_frame givess
        if (dir) {
            char path[1024];
            snprintf(path,sizeof path,"%s/%s-%u-%u",dir,part_name[cam],by_frame,pattern);
            FILE *f=fopen(path,"wb");
            CHECK(f && fwrite(&h,sizeof h,1,f)==1 && fwrite(cam_frame_data(cam,slot),h.frame_bytes,1,f)==1 && !fclose(f),"cannot write %s",path);
        }
        cam_frame_release(cam,slot);
        CHECK((p->same_rows==h.height-2)==(pattern==2),"%u lines repeat",p->same_rows);
        if (!by_frame) show();
        // The same bank again, although it no longer looks free.
        CHECK(!cam_run(&state,CamOpFrame) && state.pipe.bank==8 && state.pipe.frames==1,"second run");
    }
    // An engine that leaves the padding out when it counts frames. The picture is still found, line by line.
    power_on();
    survey();
    state.passed=EARLIER(CamOps);
    set_fault(NoPadding,0,0);
    cam_set(cam,CamByFrame,1);cam_set(cam,CamPattern,0);
    struct cam_frame_header h;
    unsigned slot;
    CHECK(!cam_run(&state,CamOpFrame) && !state.pipe.partial && cam_frame_hold(cam,&slot,&h) && h.stride==P->stride,"no padding");
    check_lines(slot,0,1,P->line);
    cam_frame_release(cam,slot);
    printf("ok frame: %u of %u pieces, every sampled pixel as sent, both engine modes, with and without padding, twice in one boot\n",PIECES,PIECES);
}

// ---- Page tables, by brute force over the whole 36-bit space ----
static void tables(void)
{
    power_on();
    survey();
    for (unsigned slots=1;slots<=CAM_SLOTS;slots++) {
        struct cam_state c=state;
        CHECK(cam_hw_reserve(cam,slots) && route_tables(&c,slots),"tables");
        const uint64_t *t=(const uint64_t *)page_tables.ram;
        unsigned pages=0;
        for (uint64_t v=0;v<1ull<<36;) {
            if (!(v&((1ull<<30)-1)) && !(t[v>>30]&1)) {v+=1ull<<30;continue;}
            const uint64_t pa=walk(t,page_tables.pa,(unsigned)page_tables.bytes,v);
            const unsigned s=v>=0x10000000 ? (unsigned)((v-0x10000000)/P->iova_step) : ~0u,at=(unsigned)((v-0x10000000)%P->iova_step);
            if (s<slots && at<PIECES*4096) CHECK(pa==scattered(cam,s,at/CAM_CPU_PAGE)+at%CAM_CPU_PAGE,"%llx leads to %llx",(unsigned long long)v,(unsigned long long)pa);
            else CHECK(!pa,"%llx is mapped",(unsigned long long)v);
            pages+=pa!=0;
            v+=4096;
        }
        CHECK(pages==PIECES*slots,"%u pages",pages);
    }
    printf("ok tables: in 64 GiB exactly the %u pages of each frame are mapped, everything around them faults\n",PIECES);
}
static void smmu_door(void)
{
    power_on();
    survey();
    for (unsigned with=0;with<2;with++) {
        claim.slot=with ? 50 : 0;claim.bank=with ? 20 : 0;
        unsigned writes=0,wide_ones=0;
        for (uint32_t off=0;off<0x100000;off+=4) {
            if (cam_allowed(CamSmmu,off,true)) {
                writes++;
                CHECK(off==0x800+4*50 || off==0xc00+4*50 || off==0x1000+4*20 || off==0x1800+4*20 || off/4096==128+20,"smmu %x is writable",off);
            }
            wide_ones+=cam_allowed_wide(CamSmmu,off);
        }
        CHECK(writes==(with ? 12 : 0) && wide_ones==2*with,"%u writes",writes);
        for (unsigned w=0;w<CamWindows;w++) if (w!=CamSmmu) for (uint32_t off=0;off<0x20000;off+=4) CHECK(!cam_allowed_wide(w,off),"wide %u %x",w,off);
    }
    claim.slot=claim.bank=0;
    puts("ok door: no SMMU register can be written before a group and a bank are ours, then only those");
}

// ---- The ring, with readers in between ----
static struct {unsigned mode,holds,seen,longest; bool held; unsigned slot; uint64_t until; uint32_t last,stop_at; struct {bool on; unsigned slot;} all[CAM_SLOTS];} guest;
static void reader(void)
{
    struct cam_frame_header h;
    if (guest.stop_at && cam_frames_done(cam)>=guest.stop_at) cam_stop_stream();
    if (guest.mode==1) {
        if (guest.held && m.ns>=guest.until) {
            check_picture(guest.slot,0,guest.last);     // still the same, however long it was held
            cam_frame_release(cam,guest.slot);
            guest.held=false;
        } else if (!guest.held && cam_frame_hold(cam,&guest.slot,&h) && h.sequence!=guest.last) {
            CHECK(h.sequence>guest.last,"an older frame");
            guest.held=true;guest.holds++;
            guest.last=h.sequence;
            guest.until=m.ns+(guest.holds%3)*45000000ull;
            check_picture(guest.slot,0,guest.last);
        } else if (!guest.held && cam_frames_done(cam) && rings[cam].latest) cam_frame_release(cam,guest.slot);
    } else if (guest.mode==2 && guest.seen<CAM_SLOTS && cam_frame_hold(cam,&guest.slot,&h)) {   // greedy: keeps everything it can get
        if (h.sequence!=guest.last) {guest.last=h.sequence;guest.all[guest.seen].on=true;guest.all[guest.seen++].slot=guest.slot;}
        else cam_frame_release(cam,guest.slot);
    } else if (guest.mode==4) {                         // comes at the worst moment, and stays for a frame or two
        if (guest.held && m.ns>=guest.until) {cam_frame_release(cam,guest.slot);guest.held=false;}
        if (!guest.held && between && cam_frame_hold(cam,&guest.slot,&h)) {guest.held=true;guest.holds++;guest.until=m.ns+50000000;}
    } else if (guest.mode==5) {                         // the lens: two more places, and a 0, which means nothing while it runs
        const unsigned n=cam_frames_done(cam);
        if (n) cam_set(cam,CamFocus,n<3 ? 1200 : n<6 ? 0 : 350);
    } else if (guest.mode==3 && cam_frames_done(cam)==2) {cam_set(cam,CamExposure,2000);cam_set(cam,CamGain,64);cam_set(cam,CamPattern,2);}
    if (guest.mode==2 && m.ns>=guest.until) for (unsigned i=0;i<CAM_SLOTS;i++) if (guest.all[i].on) {guest.all[i].on=false;cam_frame_release(cam,guest.all[i].slot);}
}
static void run_ring(unsigned mode,unsigned frames,unsigned stop_at,uint64_t until)
{
    power_on();
    survey();
    state.passed=EARLIER(CamOps);
    cam_set(cam,CamPattern,0);cam_set(cam,CamFrames,frames);
    memset(&guest,0,sizeof guest);
    guest.mode=mode;guest.stop_at=stop_at;guest.until=m.ns+until;
    const struct model was=m;
    m.used=0;
    tick=reader;
    const int rc=cam_run(&state,CamOpRing);
    tick=NULL;
    if (guest.held) cam_frame_release(cam,guest.slot);
    honest(&was);
    CHECK(!rc,"ring");
    all_back();
    expect_log("route+ engine+ stream+ stream- engine- "," route-");
    show();
}
static void streams(void)
{
    run_ring(0,20,0,0);
    CHECK(state.pipe.frames==20 && m.engine_frames==20 && !m.dropped && !state.pipe.reused && !state.pipe.no_done,"frames=%u dropped=%u",state.pipe.frames,m.dropped);
    const uint64_t each=(state.pipe.last_ns-state.pipe.first_ns)/19;
    CHECK(each>33000000 && each<33700000,"%llu ns a frame",(unsigned long long)each);
    run_ring(1,40,0,0);                                 // a reader that takes its time never sees a frame change
    CHECK(guest.holds>=8 && !m.dropped && !state.pipe.reused,"holds=%u dropped=%u",guest.holds,m.dropped);
    run_ring(2,0,12,3000000000ull);                     // one that lets nothing go: frames are lost, none is spoiled
    CHECK(guest.seen>=3 && state.pipe.reused && state.pipe.frames>12,"seen=%u reused=%u",guest.seen,state.pipe.reused);
    run_ring(4,20,0,0);
    CHECK(guest.holds>=5 && !state.pipe.reused,"holds=%u reused=%u",guest.holds,state.pipe.reused);
    run_ring(0,0,7,0);
    CHECK(state.pipe.frames>=7 && state.pipe.frames<=8,"stopped after %u",state.pipe.frames);
    run_ring(3,6,0,0);
    struct cam_frame_header h;
    unsigned slot;
    CHECK(cam_frame_hold(cam,&slot,&h) && h.exposure==2000 && h.gain==64 && h.pattern==2,"settings did not arrive");
    CHECK(cam==CamMain ? m.last_gain==8192 && m.last_exposure==2000 : cam ? m.last_gain==512 && m.last_exposure==2000 : m.last_gain==64 && m.last_exposure==2000,"the sensor got gain %u, exposure %u",m.last_gain,m.last_exposure);
    cam_frame_release(cam,slot);
    puts("ok ring: 30 frames a second without a gap, held frames stay whole, limit, stop, settings while it runs");
    // A frame that is still being read when the next operation begins: it waits, then gives up without touching anything.
    CHECK(cam_frame_hold(cam,&slot,&h),"no frame");
    CHECK(cam_run(&state,CamOpFrame)==EIO && !state.item[CamItemTitan].touched && !cam_frame_hold(cam,&slot,&h),"ran over a reader");
    cam_frame_release(cam,slot);
}
static void options(void)
{
    for (unsigned o=0;o<CamOptions;o++) {
        const struct cam_choice k=cam_choice(cam,o);
        const unsigned a=(cam+1)%CamSensors,b=(cam+2)%CamSensors;
        const uint32_t others[2]={cam_get(a,o),cam_get(b,o)};
        CHECK(cam_set(cam,o,k.low) && cam_set(cam,o,k.high) && !cam_set(cam,o,k.high+1) && !cam_set(cam,o,k.low-1) && cam_get(cam,o)==k.high && cam_set(cam,o,k.normal),"%s",k.name);
        CHECK(cam_get(a,o)==others[0] && cam_get(b,o)==others[1],"%s of another camera changed",k.name);
    }
    CHECK(!cam_set(cam,CamOptions,0) && !cam_get(cam,CamOptions) && !cam_set(CamSensors,0,0) && !cam_get(CamSensors,0) && !cam_set(0,CamOptions,1),"unknown option or camera");
    // Gain for the IMX615 and the IMX890: the code that Linux would write, for every value, never above its limit, never less light for more gain.
    const struct cam_state c={.sensor=cam};
    if (cam==CamMain) for (uint32_t g=32,last=0;g<=2048;g++) {
        const uint32_t code=gain_code(&c,g);
        const double is=16384./(16384-code),want=g/32.;
        CHECK(code<=16128 && code>=last && is/want>.997 && is/want<1.003,"gain %u: code %u",g,code);
        last=code;
    } else if (cam) for (uint32_t g=32,last=0;g<=512;g++) {
        const uint32_t code=gain_code(&c,g);
        const double is=1024./(1024-code),want=g/32.;
        CHECK(code<=960 && code>=last && is/want>.985 && is/want<1.015,"gain %u: code %u",g,code);
        last=code;
    } else CHECK(gain_code(&c,77)==77,"gain");
    CHECK(cam_set(cam,CamFocus,1)==(cam==CamMain) && cam_set(cam,CamFocus,4095)==(cam==CamMain) && cam_set(cam,CamFocus,0) && !cam_get(cam,CamFocus),"a motor");
    if (cam==CamMain) CHECK(gain_code(&c,32)==0 && gain_code(&c,64)==8192 && gain_code(&c,2048)==16128 && cam_get(cam,CamFocus)==0,"gain, focus");
    if (cam==CamFront) CHECK(gain_code(&c,32)==0 && gain_code(&c,64)==512 && gain_code(&c,512)==960,"gain");
}
static void picture_failures(void)
{
    enum {Survey=1, Clean=2, Works=4, Down=8, Late=16};      // Late: also stops on the way up
    static const struct {enum fault f; unsigned places,first,last; const char *why; unsigned how;} list[]={
        {PllWasOn,1,6,10,"PLL0 is not off",Survey},{PllNoLock,1,7,10,"PLL0 did not lock",Clean},
        {SmmuTaken,4,6,10,"a camera stream is already routed",Clean},{SmmuFull,1,6,10,"no free SMMU group",Clean},{SmmuNoBank,1,6,10,"no free SMMU bank",Clean},
        {SmmuGlobal,1,6,10,"SMMU is not as the other drivers know it",Clean},{SmmuOther,1,6,10,"SMMU control is not as at the handoff",Clean},
        {RouteLeaseGone,1,6,10,"the SMMU is held by another driver",Clean},{NoMemory,1,9,10,"no memory for the frames",Survey},{BadMemory,2,9,10,"frame memory is not usable",Survey},
        {ReceiverDead,1,6,10,"not the receiver we know",Clean},{ReceiverOther,1,6,10,"not the receiver we know",Clean},{EngineDead,1,6,10,"write engine does not answer",Clean},
        {ReceiverNoReset,1,8,10,"receiver reset did not finish",Clean},{SensorSilent,1,8,8,"no packets",Clean},{SensorSilent,1,9,10,"no frame arrived",Clean},
        {Crc,1,8,8,"packets with errors",Clean},{ShortLines,1,8,8,NULL,Clean},{FewPackets,1,8,8,"too few packets",Clean},
        {NoDone,1,9,10,NULL,Works},{EngineIdle,1,9,10,"no frame arrived",Clean},{EngineWild,1,9,10,"the write engine left its frame",Clean},
        {EngineBefore,1,9,10,"the write engine left its frame",Clean},{EngineMoving,1,9,10,NULL,Down},{HalfFrame,1,9,10,"no frame was complete",Clean},{SmmuBusy,1,9,10,"SMMU did not finish",Down|Late},
        {RouteEdited,1,9,10,"SMMU bank does not hold our settings",Clean}};
    for (unsigned i=0;i<sizeof list/sizeof *list;i++) for (unsigned op=list[i].first;op<=list[i].last;op++) for (unsigned at=0;at<list[i].places;at++) {
        const bool smmu_fault=list[i].f>=SmmuTaken && list[i].f<=RouteLeaseGone;
        const int rc=attempt(op,list[i].f,at,0);
        const bool passes=(list[i].how&Works) || (cam==CamMain && list[i].f==ShortLines) || (smmu_fault && (op==CamOpPll || op==CamOpStream));
        CHECK(!rc==passes,"%s op %u: rc=%d",fault_name[list[i].f],op,rc);
        if (!passes && list[i].why) CHECK(state.up.why && !strcmp(state.up.why,list[i].why),"%s op %u: %s",fault_name[list[i].f],op,state.up.why ? state.up.why : "-");
        if (list[i].how&Down) CHECK(!state.up.why==!(list[i].how&Late) && state.down.why && !state.spent,"%s",fault_name[list[i].f]);
        if (list[i].f!=ReceiverNoReset && !(list[i].how&Down)) CHECK(!state.down_faults,"%s op %u",fault_name[list[i].f],op);
        CHECK(!state.spent,"%s op %u",fault_name[list[i].f],op);
        if (list[i].how&Survey) for (unsigned n=0;n<CamItems;n++) CHECK(!state.item[n].touched,"%s: %s touched",fault_name[list[i].f],item_name(&state,n));
        if (list[i].f==NoDone) CHECK(state.pipe.no_done==state.pipe.frames && !state.pipe.partial,"unreported=%u",state.pipe.no_done);
        if (list[i].f==EngineWild) CHECK(state.pipe.faults && state.pipe.fault_address==CAM_IOVA+PIECES*4096,"fault at %x",state.pipe.fault_address);
        if (list[i].f==EngineBefore) CHECK(state.pipe.faults && state.pipe.fault_address==CAM_IOVA-64,"fault at %x",state.pipe.fault_address);
        if (op==list[i].last && !at) printf("   %-16s op %2u: %s%s%s\n",fault_name[list[i].f],op,state.up.why ? state.up.phase : state.down.why ? state.down.phase : "ok",
            trouble() ? ": " : "",state.up.why ? state.up.why : state.down.why ? state.down.why : "");
    }
    // Clocks and sources of the picture path that stick, in each operation that uses them. In 6 only cphy_rx is written at all.
    static const enum fault stuck[]={ClockStuckOff,ClockStuckOn,SourceNoStart,SourceNoSwitch};
    for (unsigned op=6;op<=10;op++) for (unsigned i=0;i<4;i++) for (unsigned at=BaseClocks;at<(i<2 ? ClkCount : RcgCount);at++) {
        attempt(op,stuck[i],at,0);
        if (i!=1 && !(op==CamOpLook && i>1 && at>MRx)) CHECK(trouble(),"%s %u went unnoticed in op %u",fault_name[stuck[i]],at,op);
    }
    // Only shown: a line header that nobody knows, a receiver that is too slow. The count and the errors decide.
    if (cam==CamMain) for (unsigned i=0;i<3;i++) {
        static const enum fault f[3]={ShortLines,NoHeader,TooSlow};
        static const char *const says[3]={"line=2496 bytes type=2b","line=0 bytes type=00","line=5120 bytes type=2b, RECEIVER TROUBLE 8000"};
        char text[2048];
        CHECK(!attempt(CamOpStream,f[i],0,0),"%s",fault_name[f[i]]);
        cam_summary(&state,text,sizeof text);
        CHECK(strstr(text,says[i]),"%s",text);
    }
    if (cam==CamMain) {                                 // nothing arrives: the detail still says how the trios are
        static char text[16384];
        CHECK(attempt(CamOpStream,SensorSilent,0,0),"no packets");
        state.pipe.rx_irq=0;
        cam_detail(&state,text,sizeof text);
        CHECK(strstr(text,"\ncsiphy1 status ") && strstr(text,"\ntrios after the start=11 11 11, last="),"%s",text);
    }
    // Wrong wait in the receiver's lanes: no packets, and a clean end.
    power_on();
    survey();
    state.passed=EARLIER(CamOps);
    cam_set(cam,CamSettle,50);
    CHECK(cam_run(&state,CamOpStream)==EIO && !strcmp(state.up.why,"no packets") && !state.down_faults,"settle");
    puts("ok failures of the picture path: each one stops where it should, powers down, and leaves the SMMU as it was");
}

// ---- The focus motor: without power unless asked for, in small steps up and down, always off again ----
static void focus(void)
{
    static const unsigned to[]={1,63,64,351,500,3291,4095};
    for (unsigned op=8;op<=9;op++) for (unsigned i=0;i<sizeof to/sizeof *to;i++) {
        with_focus=to[i];
        CHECK(!attempt(op,None,0,0),"focus %u",to[i]);
        all_back();
        CHECK(m.motor.top==to[i] && !m.motor.awake && !m.motor.position && !m.rail[Motor].on && state.focus==to[i],"top %u, now %u",m.motor.top,m.motor.position);
        CHECK(m.motor.moves==2*(to[i]/64+1),"%u moves",m.motor.moves);
        char want[1024],text[2048];
        snprintf(want,sizeof want,"%sldoi7+ motor+ %sstream+ stream- %smotor- ldoi7- %s%s",P->on,op==9 ? "route+ engine+ " : "",op==9 ? "engine- " : "",P->off,op==9 ? " route-" : "");
        CHECK(!strcmp(m.log,want),"order\n got  %s\n want %s",m.log,want);
        cam_summary(&state,text,sizeof text);
        snprintf(want,sizeof want,"; focus motor at %u",to[i]);
        CHECK(strstr(text,want),"%s",text);
    }
    with_focus=0;
    // Not in the steps before: there is nothing to look at yet.
    for (unsigned op=4;op<=7;op++) {with_focus=500;CHECK(!attempt(op,None,0,0) && !state.item[CamItemRailFocus].touched && !m.motor.moves,"op %u moves the lens",op);}
    with_focus=0;
    // While pictures run the lens goes straight to a new place. Without power at the start it stays without.
    for (unsigned powered=0;powered<2;powered++) {
        power_on();
        survey();
        state.passed=EARLIER(CamOps);
        cam_set(cam,CamPattern,0);cam_set(cam,CamFrames,12);cam_set(cam,CamFocus,powered ? 500 : 0);
        memset(&guest,0,sizeof guest);
        guest.mode=5;
        const struct model was=m;
        m.used=0;
        tick=reader;
        const int rc=cam_run(&state,CamOpRing);
        tick=NULL;
        honest(&was);
        all_back();
        CHECK(!rc && !m.dropped && state.item[CamItemRailFocus].touched==(powered!=0) && m.motor.top==(powered ? 1200 : 0) && state.focus==(powered ? 350 : 0),"top %u, last %u, dropped %u",m.motor.top,state.focus,m.dropped);
    }
    // Trouble with the motor alone: the camera stops, everything goes off, and what stays on is named.
    static const struct {enum fault f; unsigned at; const char *why; bool locked;} list[]={{VoltIgnored,4,"rail voltage did not take",false},
        {OnIgnored,4,"rail did not turn on",false},{CciNack,2,"no acknowledge from the focus motor, 0x0c",false},{OffIgnored,0,NULL,true},{RailWasOn,4,"camera rail is already on",false}};
    for (unsigned i=0;i<sizeof list/sizeof *list;i++) {
        with_focus=500;
        CHECK(attempt(CamOpStream,list[i].f,list[i].at,0),"%s",fault_name[list[i].f]);
        CHECK(state.spent==list[i].locked && (!list[i].why || !strcmp(state.up.why,list[i].why)),"%s: %s",fault_name[list[i].f],state.up.why);
        if (list[i].locked) CHECK(state.item[CamItemRailFocus].end==CamLost,"the motor's rail");
    }
    with_focus=0;
    puts("ok focus: no power unless asked for, steps of 64 up and down, asleep before its rail goes off, straight moves while pictures run");
}

// ---- One after the other in one boot, and what one leaves for the others ----
static bool all_steps(struct cam_state *s)
{
    state=*s;
    bool ok=true;
    for (unsigned op=1;op<=10 && ok;op++) if (op!=CamOpIdStock) ok=!cam_run(&state,op);
    *s=state;
    return ok;
}
static void all_cameras(void)
{
    enum {N=CamSensors};
    struct cam_state s[N]={{.sensor=0},{.sensor=1},{.sensor=2}};
    struct cam_frame_header h[N];
    unsigned slot[N];
    cam=0;
    power_on();
    static const uint8_t turns[]={0,1,2,0,2,1,0};       // each after each other one
    for (unsigned turn=0;turn<sizeof turns;turn++) {
        cam=turns[turn];
        uint32_t before[N];
        for (unsigned i=0;i<N;i++) before[i]=cam_frames_done(i);
        CHECK(all_steps(&s[cam]),"turn %u",turn);
        for (unsigned i=0;i<N;i++) CHECK((cam_frames_done(i)==before[i])==(i!=cam),"frames of camera %u",i);
        CHECK(s[cam].pipe.bank==8 && shared.parked,"bank %u",s[cam].pipe.bank);                 // the same bank for all, never a second one
        CHECK(!m.streaming && !domain(),"left on");
    }
    // All newest frames can be read, each in its own shape, and hold against each other.
    for (cam=0;cam<N;cam++) CHECK(cam_frame_hold(cam,&slot[cam],&h[cam]) && h[cam].width==P->width && h[cam].sensor==cam,"frame of camera %u",cam);
    for (cam=0;cam<N;cam++) cam_frame_release(cam,slot[cam]);
    // The order of the operations counts for each camera alone.
    for (unsigned first=0;first<N;first++) {
        cam=first;
        power_on();
        s[first]=(struct cam_state){.sensor=first};
        CHECK(all_steps(&s[first]),"camera %u",first);
        const unsigned before=m.accesses;
        for (cam=0;cam<N;cam++) if (cam!=first) {
            state=(struct cam_state){.sensor=cam};
            for (unsigned op=2;op<=10;op++) CHECK(cam_run(&state,op)==EAGAIN && m.accesses==before,"what camera %u passed opened %u for camera %u",first,op,cam);
        }
    }
    // Something that does not come back locks all.
    for (unsigned first=0;first<N;first++) {
        cam=first;
        power_on();
        survey();
        set_fault(OffIgnored,0,0);
        CHECK(cam_run(&state,CamOpIdLinux)==EIO && state.spent && cam_locked(),"a rail that stays on");
        set_fault(None,0,0);
        for (cam=0;cam<N;cam++) if (cam!=first) {
            state=(struct cam_state){.sensor=cam};
            const unsigned touched=m.accesses;
            char text[2048];
            for (unsigned op=1;op<=10;op++) CHECK(cam_run(&state,op)==ENXIO && m.accesses==touched,"camera %u runs although camera %u is stuck",cam,first);
            cam_summary(&state,text,sizeof text);
            CHECK(strstr(text,"LOCKED until reboot (by another camera)"),"%s",text);
        }
    }
    cam=0;
    state=(struct cam_state){.sensor=N};
    CHECK(cam_run(&state,1)==EINVAL,"one camera too many");
    puts("ok all: in turns in one boot, one SMMU bank, own frames, own permissions; what one leaves on locks all");
}
