bool simStopped(){return stop;}
static bool level4(unsigned ms) {
    for (uint64_t end=timeMs+ms; timeMs<end; IOSleep(5))
        if (gate.ready()==4 && gate.level()==4 && !strcmp(gate.phase(),"running")) return true;
    return false;
}
static void climbed(unsigned ms,const char *what) {
    if (!level4(ms)) { gate.print(what); assert(false); }
    unsigned f=gate.flips; gate.idle=false; IOSleep(200); assert(gate.flips>f+5);
}
static unsigned until(function<bool()> done,unsigned ms) {
    uint64_t t0=timeMs;
    while (!done()) { assert(timeMs-t0<ms); IOSleep(1); }
    return unsigned(timeMs-t0);
}
static void begin() {
    assert(!pong_panel_request(Mode,1)); IOSleep(300);
    assert(!pong_panel_request(Mode,2) && !pong_panel_request(Target,1024)); IOSleep(300);
    assert(!pong_panel_request(Mode,3) && !pong_panel_request(Key,1)); IOSleep(300);
    assert(!pong_panel_request(Key,2)); IOSleep(300); lit();
}
static void dark() { out(); assert(!pong_dpu_busy() && gate.clean() && gate.held()); }
static void joined() {
    begin();
    climbed(10000,"first climb");
    gate.print("auto");
    puts("PASS automatic climb with the panel worker, key mode 2 and display PM on");

    // Power key at level 4, one minute dark, power key again.
    held=true; IOSleep(100); held=false; uint64_t t=timeMs;
    unsigned off=until([]{return get(State)==3;},1000);
    dark(); IOSleep(60000); dark(); assert(displayOff && now(HoldMs)<=60);
    const size_t dsiFrames=dsi.host.frames.size();
    held=true; unsigned on=until([]{return get(State)==2;},1000); IOSleep(100); held=false; t=timeMs;
    assert(dsi.host.frames.size()>dsiFrames && !gate.held());
    climbed(8000,"after key wake");
    printf("PASS key sleep at level 4: copied path after %d ms, panel off %u ms after release, lit %u ms after the press, flipping again %llu ms later\n",
           get(HoldMs),off,on,(unsigned long long)(timeMs-200-t));
    assert(gate.resumes()==1 && !gate.falls() && !gate.tries());

    // A system sleep takes the display's power, only from a sleeping panel. Nobody touches a register until the wake has brought it back.
    assert(!gate.powerOff());
    for (unsigned fails=0;fails<3;fails++) {
        press(100); until([]{return get(State)==3;},1500); dark();
        assert(gate.powerOff() && pong_panel_begin_dcs()==EBUSY && !pong_dpu_request(4)); IOSleep(60000); dark();
        assert(gate.cold && !gate.badAccesses()); gate.failUps=fails;
        press(100); IOSleep(700); lit(); assert(!gate.cold && gate.ups==fails+1);
        climbed(8000,"after a system sleep");
    }
    assert(!pong_dpu_auto(1) && !gate.falls());
    puts("PASS system sleep: no register while the power is off, back before the panel wakes, also at the third try");

    // Never a pause between two frames. Early flips must not starve the hold.
    gate.busy=true; IOSleep(3000); unsigned early=gate.earlyFlips, naps=gate.naps(); assert(getenv("EARLY")?early>60 && naps>200:!early);
    for (int i=0;i<20;i++) {
        press(100); until([]{return get(State)==3;},500); dark(); IOSleep(500);
        press(100); IOSleep(300); lit(); climbed(8000,"busy");
        IOSleep(1000);
    }
    gate.touchLost=true; until([]{return !gate.level();},200); lit(); assert(gate.clean()); gate.touchLost=false;
    climbed(20000,"USB back, busy");
    printf("PASS 20 sleeps while frames follow each other without a pause: %u early flips, gate opened %u times in flight, longest gap between ticks %llu ms, slowest hold %d ms\n",
           gate.earlyFlips,gate.naps(),(unsigned long long)gate.longestTick,get(HoldMs));
    assert(gate.longestTick<=150);
    // Another thread enters the gate in the middle of a flight and stops.
    for (int i=0;i<(getenv("EARLY")?3:0);i++) {   // mid-flight stops need early flips
        unsigned n=gate.clientStops; gate.clientStop=true; until([=]{return gate.clientStops==n+1;},500);
        IOSleep(50); lit(); assert(gate.clean() && !gate.blocked() && !gate.quarantined());
        press(100); until([]{return get(State)==3;},1500); dark(); IOSleep(900); press(100); IOSleep(600); lit();
        climbed(95000,"client stop");
    }
    gate.busy=false; assert(!pong_dpu_auto(1)); IOSleep(200);
    puts("PASS a stop from another thread waits for the flight, then sleep and climb work as before");
    const unsigned resumed=gate.resumes(), fallen=gate.falls();

    // The idle timer: WindowServer blanks first. A tap changes nothing, the key wakes.
    displayOff=true; IOSleep(1000); dark(); IOSleep(20000); dark();
    size_t before=reports.size();
    assert(!pong_touch_inject("tap 540 1200")); IOSleep(700); dark(); assert(reports.size()==before);
    press(100); IOSleep(700); lit(); assert(reports.size()==before);
    climbed(8000,"after timer"); assert(gate.resumes()==resumed+1);
    puts("PASS idle timer sleep, a swallowed tap and the key, zero-copy comes back");

    // Panel-only sleep: WindowServer keeps presenting into the void.
    answers=false; press(100); IOSleep(4000); dark(); unsigned s=gate.skipped; IOSleep(1000);
    assert(!displayOff && gate.skipped>s+50); press(100); IOSleep(500); lit(); climbed(8000,"panel only");
    answers=true; assert(gate.resumes()==resumed+2 && gate.falls()==fallen);
    puts("PASS panel-only sleep with frames still coming, zero-copy comes back");

    // An idle desktop after the wake: one frame is enough.
    press(100); IOSleep(3000); dark(); gate.idle=true; press(100); IOSleep(500); lit();
    assert(level4(8000)); gate.idle=false; IOSleep(100);
    puts("PASS wake to an almost still desktop climbs too");

    // Sleep lands anywhere in the climb after a wake.
    unsigned levels=0;
    for (unsigned gap=0;gap<2600;gap+=67) {
        press(100); until([]{return get(State)==3;},1500); dark(); IOSleep(900); dark();
        press(100); until([]{return get(State)==2;},1500); lit(); IOSleep(gap); levels|=1u<<gate.ready();
    }
    lit(); climbed(10000,"after 39 cuts");
    printf("PASS 39 sleeps cut into the climb (levels seen %02x), copied path before every one\n",levels);
    assert(levels==0x1f && gate.falls()==fallen && !now(HoldFails));

    // Brightness keeps moving while flipping, sleeping and waking.
    for (int i=0;i<400;i++) {
        assert(!pong_panel_request(Target,100+i*4)); IOSleep(23);
        if (i%80==40) { held=true; IOSleep(70); held=false; }
    }
    IOSleep(3000); if (get(State)==3) press(100);
    IOSleep(1000); lit(); assert(get(Applied)==get(Target)); climbed(10000,"brightness");
    puts("PASS brightness over DCS during flips, sleeps and wakes, last value applied");

    // By hand, without the automatic climb.
    assert(!pong_dpu_auto(0) && !pong_dpu_request(0)); IOSleep(20000); assert(!gate.level() && gate.clean());
    press(100); IOSleep(2000); dark(); press(100); IOSleep(5000); lit(); assert(!gate.level());
    for (unsigned n=1;n<=4;n++) {
        assert(!pong_dpu_request(n)); until([=]{return gate.ready()==n;},2000);
        press(100); IOSleep(2000); dark(); press(100); IOSleep(4000); lit();
        assert(gate.ready()==n && gate.level()==n);
    }
    assert(!pong_dpu_request(0)); IOSleep(500);
    press(100); IOSleep(2000); dark(); assert(!pong_dpu_request(4)); IOSleep(3000); dark();
    press(100); IOSleep(500); climbed(8000,"asked in the dark");
    puts("PASS levels 1 to 4 set by hand survive sleep, a request in the dark waits for the wake, zero stays zero");
    assert(!pong_dpu_auto(1));

    // A refused flip right after the wake: lit, copied, one try, up again.
    press(100); IOSleep(2000); dark(); gate.breakFlip=true; press(100);
    until([=]{return gate.falls()==fallen+1;},9000); lit(); assert(gate.clean() && gate.tries()==1);
    IOSleep(5000); lit(); assert(!gate.level()); climbed(12000,"after a refusal");
    // USB gone while dark.
    press(100); IOSleep(1000); dark(); gate.touchLost=true; IOSleep(3000); press(100); IOSleep(5000);
    lit(); assert(!gate.level() && !strcmp(gate.phase(),"prereq")); gate.touchLost=false;
    climbed(15000,"USB back");
    puts("PASS refusal after the wake leaves a lit copied panel and retries, USB loss waits");

    // Transient DSI error on sleep-out: second attempt lights it.
    press(100); IOSleep(1000); dark(); dsi.host.failure=4; dsi.host.failures=1;
    press(100); IOSleep(1500); dsi.host.failure=0; lit(); climbed(10000,"wake retry");
    puts("PASS one sleep-out command that was never launched is retried and lights the panel");
    gate.print("end");
    stop=true;
}
static function<void()> faultsFor(string kind) {
    return [=]{
        begin(); climbed(10000,"first climb");
        const size_t before=reports.size();
        if (kind=="rollback") {
            // The pipe can't be restored: never sleep over it.
            gate.breakRollback=true; answers=false; press(100);
            until([]{return get(HoldFails)==1;},3000); IOSleep(100);
            assert(gate.quarantined() && get(State)==2 && !panelSkips() && !get(KeyBlank));
            answers=true; press(100); IOSleep(20000);
            assert(displayOff && get(State)==2 && !panelSkips()); displayOff=false; IOSleep(1000); lit();
            assert(!pong_touch_inject("tap 540 1200")); IOSleep(200); assert(reports.size()==before+2);
            assert(!strcmp(gate.phase(),"quarantine") && pong_dpu_auto(1)==EIO && pong_dpu_busy() && pong_dpu_request(1)==EBUSY);
            puts("PASS failed rollback: panel stays lit, touch works, no sleep, no retry");
        } else if (kind=="sleep" || kind=="error" || kind=="stuck") {
            // sleep: 28 went out, 10 was never launched. The others hit 28.
            dsi.host.failure=kind=="sleep"?4:kind=="error"?3:2; dsi.host.failures=1;
            if (kind=="sleep") dsi.host.hit=[](unsigned h){return h==0x80050010;};
            const size_t n=dsi.host.frames.size();
            press(100); IOSleep(3000);
            assert(get(State)==-1 && !panelSkips() && !get(KeyBlank) && !gate.level() && gate.clean());
            const size_t sent=dsi.host.frames.size()-n;
            assert(sent==(kind=="sleep"?5:1)); // 28, then the whole sleep-out tail
            displayOff=false; IOSleep(30000); assert(!gate.level() && gate.held() && gate.copies>1000);
            assert(!pong_touch_inject("tap 540 1200")); IOSleep(200); assert(reports.size()==before+2);
            printf("PASS sleep-in %s: worker stops, copied path only, touch works, %zu commands\n",kind.c_str(),sent);
        } else if (kind=="cold") {
            press(100); IOSleep(1000); dark(); assert(gate.powerOff()); gate.failUps=1000;
            const size_t n=dsi.host.frames.size();
            press(100); IOSleep(30000);
            assert(get(State)==-1 && !panelSkips() && !gate.level() && gate.held() && gate.cold && !gate.badAccesses() && dsi.host.frames.size()==n);
            puts("PASS display side not rebuilt: worker stops, no register is touched");
        } else {
            press(100); IOSleep(1000); dark(); dsi.host.failure=3;
            press(100); IOSleep(3000);
            assert(get(State)==-1 && !panelSkips() && !gate.level() && gate.clean());
            IOSleep(30000); assert(!gate.level() && gate.held());
            puts("PASS sleep-out refused three times: worker stops, copied path only");
        }
        stop=true;
    };
}
static function<void()> fuzz(unsigned seed) {
    return [=]{
        mt19937 rng(seed);
        auto pick=[&](unsigned n){return unsigned(rng()%n);};
        begin(); strict=false;
        assert(!pong_panel_request(TouchWake,int(seed&1)));
        unsigned presses=0,taps=0;
        for (unsigned i=0;i<1500;i++) {
            switch (pick(14)) {
            case 0: case 1: case 2: held=true; IOSleep(40+pick(400)); held=false; presses++; break;
            case 3: case 4: (void)pong_touch_inject("tap 540 1200"); taps++; break;
            case 5: displayOff=true; break;
            case 6: if (displayOff) displayOff=false; break;
            case 7: (void)pong_panel_request(Target,10+pick(2000)); break;
            case 8: (void)pong_dpu_request(pick(5)); break;
            case 9: (void)pong_dpu_auto(pick(4)?1:0); break;
            case 10: gate.touchLost=!pick(4); break;
            case 11: gate.set=pick(3); break;
            case 12: gate.idle=pick(2); gate.busy=pick(2); if (!pick(6)) gate.clientStop=true; break;
            case 13: if (!pick(4)) gate.breakFlip=true; answers=pick(5); break;
            }
            IOSleep(pick(3)?pick(300):pick(4000));
            if (get(State)==-1 || gate.quarantined() || now(HoldFails)) {
                printf("step %u t=%llu state=%d quarantine=%d holdFails=%u\n",i,(unsigned long long)timeMs,get(State),gate.quarantined(),now(HoldFails));
                gate.print("stopped"); gate.why(); assert(false);
            }
            if (get(State)==3) { assert(!pong_dpu_busy() && gate.clean()); if (i&1) assert(gate.powerOff() || get(State)!=3 || pong_dpu_busy()); }
        }
        gate.touchLost=gate.breakFlip=gate.idle=gate.clientStop=false; answers=true; IOSleep(5000);
        if (get(State)==3) { press(100); IOSleep(1500); }
        lit(); assert(!pong_dpu_auto(1)); climbed(120000,"end of fuzz");
        press(100); IOSleep(2000); dark(); press(100); IOSleep(500); lit(); climbed(10000,"last wake");
        printf("PASS fuzz %u: %u presses, %u taps, %d sleeps' worth of skips, climbs=%u drops=%u resumes=%u falls=%u flips=%u copies=%u\n",
               seed,presses,taps,get(Skips),gate.climbs(),gate.drops(),gate.resumes(),gate.falls(),gate.flips,gate.copies);
        stop=true;
    };
}
