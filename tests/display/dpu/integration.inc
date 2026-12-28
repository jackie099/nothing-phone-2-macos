    // The display gate owns software state and pins. Hold the shared link
    // only around hardware work. No DCS in the gap before stop() on failure.
    bool transact(unsigned target,unsigned addr=0,unsigned row=0) {
        Transfer guard;
        latchStart=micros();undoing=target==0;
        if(!guard.lock || dcsFailed)return miss(Link,0,1,0,Prereq);
        bool ok=false;
        switch(target) {
        case 0:
            ok=pipeDirty?latch(Gop,stride,false,true):(!timingDirty || (clocks(false) && resumeAuto()));
            break;
        case 2: ok=surveyBank(false) && boundary() && latch(Gop,stride,false);break;
        case 3: ok=enable() && latch(Alias,stride,false) && latch(Gop,stride,false);break;
        case 4: ok=latch(addr,row,true);break;
        }
        linkUnsafe=!ok && (pipeDirty || timingDirty);
        return ok;
    }
    // AUTO handoff rehearsal and restart. Waipio retains dpu4 sequencing.
    bool boundary() {
        unsigned before;
        if(!edge(before))return miss(Read,mdp(Intf+0xac),1,0,Access);
        const uint64_t begin=micros();
        bool busy=false;
        stats.waitStep.set(1);
        for(unsigned i=0;i<42 && micros()-begin<42000;i++) {
            IOSleep(1);
            if(!sample())return false;
            if(stats.flush.get()) {
                if(busy)return miss(Pending,mdp(FlushReg),0,stats.flush.get(),Changed);
                continue;
            }
            stats.waitStep.set(2);
            unsigned n=stats.frame.get();
            if(n==before)continue;
            if(!passed(before,n))return miss(Frame,mdp(Intf+0xac),before+1,n,Stalled);
            if(command) {
                if(stats.dsiStatus.get()&4)busy=true;
                stats.waitStep.set(busy?4:3);
                if(!busy || !idle())continue;
            }
            lastFrame=n;lastUs=micros();stats.waitStep.set(0);
            return true;
        }
        if(stats.flush.get())return miss(FlushZero,mdp(FlushReg),0,stats.flush.get());
        if(stats.frame.get()==before)return miss(Frame,mdp(Intf+0xac),before+1,before);
        if(!busy)return miss(BusyOn,dsi.pa+8,4,stats.dsiStatus.get()&4);
        return waitFailure(false);
    }
    bool latch(unsigned addr,unsigned row,bool small,bool undo=false) {
        latchStart=micros();undoing=undo;
        if(index>=4 || !clocks(false))return miss(BadClock,0,1,0,Clock);
        if(outstanding && (!undo || !drain(true)))return false;
        unsigned pending;
        if(!rd(FlushReg,pending))return miss(Read,mdp(FlushReg),0,0,Access);
        if(pending && (cape() || (pending&~Flush[index]) || !undo || !boundary()))
            return miss(Pending,mdp(FlushReg),0,pending,Changed);
        if(!onlyCtl() || !modeStill() || !same(FlushReg,0) ||
           !same(Ctl+0xfc,1u<<(16+index)) || !same(Ctl+0xf4,2) ||
           !same(Ctl+0xec,0) || !same(Ctl+0xf0,0) || !same(Ctl+0x14,stats.ctl.get()) ||
           !belongs() || !smmu.is(cbPage(bank),bankDirty?stats.cbEnable.get():oldSctlr))
            return miss(Ownership,0,1,0,Changed);
        if(!undo && (!pathStill(source,scaled) || !healthy()))return reject(Changed);
        if(!undo && (!stats.requested.get() || !pong_usb_active() ||
            pong_touch_state()!=208 || pong_gpu_state()!=5))return reject(Prereq);
        const bool layout=small!=scaled || undo;
        if(small && scaled && (!shown || row!=slots[shown-1].pitch))return reject(Geometry);
        if(cape()) {
            // Prove PP0 activity on the inherited path, then discard its
            // sticky completion BEFORE touching a shadow register.
            if(!manual && !(stats.irq.get()&Pp0))return miss(PpDone,mdp(0x14),Pp0,0);
            if(!pauseAuto() || !clearDone())return false;
        }
        pipeDirty=true;
        if(layout) {
            for(unsigned i=0;i<Fields;i++)
                if(!word(Scale[i].offset,small?Scale[i].value:saved[i]))return false;
            if(!word(0x30,small?Bgrx:fmt) || !word(0x24,row))return false;
        }
        if(!word(0x14,addr) || !submit() || !verifyLatch(addr,row,small))return false;
        if(!undo && !healthy())return false;
        if(cape() && addr==Gop && !resumeAuto())return false;
        stats.waitStep.set(0);
        source=addr;scaled=small;pipeDirty=addr!=Gop || small;
        stats.txn.add();
        return true;
    }
