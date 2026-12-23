// SPDX-License-Identifier: BSD-2-Clause-Patent
// NativeLegacyDisplay members on pong. Legacy's command gate and the timer
// are both on getWorkLoop(). No retained request beyond that critical section.
    bool pongClockOn;
    bool pongSuppliedRequest;
    bool pongStopping;
    bool pongEarly;
    bool pongResting;      // nothing to show and nobody listens: the clock looks every RestMs only
    uint32_t pongStamp;    // last latched refresh, 19.2 MHz counter
    uint32_t pongRaw;      // panel period x 16 in that unit, 0 = not locked

    static uint64_t pongTicks(uint64_t raw) {
        uint64_t t;
        nanoseconds_to_absolutetime(raw * 625 / 12, &t);
        return t;
    }
    // Put vsyncNext on the next refresh of the panel. The controller latches
    // the counter at every TE edge, so the clock cannot drift against the
    // panel (115.2 Hz here, not 120) and vblanks are evenly spaced.
    void pongAdvance() {
        using namespace PongVsync;
        const uint64_t before = vsyncNext;
        const uint64_t now = mach_absolute_time();
        vsyncNext = before + vsyncInterval;
        uint32_t stamp = 0, age = 0;
        // A panel that refreshes slowly keeps its 120 Hz base. Go on from the last
        // edge, which may be a second old, until the edges are back.
        const bool sparse = pongRaw && PongLtpo::sparse();
        bool good = PongDpu::device.live() && PongDpu::device.panelEdge(stamp, age, sparse ? 60 * PongLtpo::Second : 1920000);
        if (good) PongLtpo::edge(stamp, age);
        if (good && !pongRaw) {
            pongRaw = 166720u * 16;        // 115.2 Hz, refined below
            pongStamp = stamp;
            pace.locked.add();
        } else if (good && stamp != pongStamp) {
            const uint64_t d = uint64_t(stamp - pongStamp) * 16;
            const uint64_t n = (d + pongRaw / 2) / pongRaw;
            if (!sparse && n >= 1 && n <= 16) {
                const int64_t off = int64_t(d / n) - int64_t(pongRaw);
                if (off < pongRaw / 16 && off > -int64_t(pongRaw / 16)) pongRaw = uint32_t(int64_t(pongRaw) + off / 8);
            }
            pongStamp = stamp;
        }
        if (good && !sparse && age > pongRaw / 16 * 6) good = false; // the panel runs slower or stopped
        if (!good) {
            if (pongRaw) pace.unlocked.add();
            pongRaw = 0;
            PongDpu::device.nextEdge = 0;
            if (vsyncNext <= now) {
                const uint64_t late = (now - vsyncNext) / vsyncInterval + 1;
                vsyncNext += late * vsyncInterval;
                counts.missed.add((unsigned)late);
            }
            return;
        }
        const uint64_t period = pongTicks(pongRaw) / 16;
        const uint64_t step = period * (vsyncHz >= 100 ? 1 : 2);
        uint64_t edge = now - pongTicks(age);
        if (sparse && edge < now) edge += pongTicks((now - edge) / period * pongRaw) / 16;
        uint64_t phase;
        nanoseconds_to_absolutetime(__atomic_load_n(&phaseUs, __ATOMIC_RELAXED) * 1000ull, &phase);
        uint64_t next = edge + phase;
        for (unsigned i = 0; i < 64 && (next <= now || next + period / 2 < before + step); i++) next += period;
        if (next > before + step + step / 2 && before + step > now - step) counts.missed.add();
        vsyncNext = next;
        while (edge <= now) edge += period;
        PongDpu::device.nextEdge = edge;
        PongDpu::device.period = period;
        pace.periodUs.set(pongRaw / 16 * 10 / 192);
        pace.ageUs.set(age * 10 / 192);
    }
    // The zero-copy path stopped (sleep, a refusal, early flips off), so
    // pongAdvance() is not asked any more. Forget the panel: free-running
    // clock now, a new lock from a new stamp after the wake.
    void pongUnlock() {
        if (pongRaw) PongVsync::pace.unlocked.add();
        pongRaw = 0;
        PongDpu::device.nextEdge = 0;
    }

    void pongAnnounceGated() {
        using namespace PongVsync;
        const unsigned prior = word(this, 0x21cc);
        counts.initial.set(prior);
        // ac2a78c tests requested (+21cc) BEFORE entering swap_queue.
        // The separate API power word (+21d0) is checked by swap_wait.
        pongSuppliedRequest = !prior;
        pongClockOn = enabled();
        OriginalLegacyStateRequest state = {prior ? 1u : 0u, 1, 0, 1, 1, {}};
        const int rc = applyStateRequest(&state, false);
        power(this);
        IOLog("pong-vsync: GOP initial=%u requested=%u powered=%u rc=0x%x\n",
              prior, counts.request.get(), counts.powered.get(), rc);
    }

    // Called exactly after queue_move_entry_gated succeeds (ac2b3b0).
    // The stock slot is bti c / ret on 26C5035r.
    void on_swap_queued() override {
        if (primary) PongLtpo::active(PongLtpo::Queued); // the GPU still draws it: time to speed the panel up
        pongPoint(5, PongVsync::counts.submitted.get() + 1);
        pongResume(); // while the GPU still draws: the clock has the panel's edge again before the frame is ready
        pong_edge_prime_self(); // WindowServer's main thread and the fastest core, kern.pong_edge_prime_main
        if (PongVsync::counts.submitted.add() == 1)
            IOLog("pong-vsync: first submitted\n");
    }

    // A validated frame with its GPU work done, and nothing in flight.
    bool pongFlipReady() {
        if (kicking || transferred || pongStopping || !vsyncTimer || !vsyncArmed || !PongDpu::early() ||
            !PongVsync::enabled() || !PongDpu::device.live() || PongDpu::device.due())
            return false;
        const auto *head = pendingSwapRequest();
        return head && PongVsync::word(head, kRequestMasks) == PongVsync::word(head, kRequestMasks + 4) &&
               !PongVsync::word(head, kRequestDropReasons) && isValidated(head);
    }
    // Start the flip now instead of at the next tick. The clock keeps its phase.
    void pongFlipSoon() {
        if (pongEarly) return;
        pongEarly = vsyncTimer->wakeAtTime(mach_absolute_time()) == kIOReturnSuccess;
        if (!pongEarly) pongWake();
    }
    // The panel is at its slowest rate, no frame is on its way and no process listens for refreshes. What is left for the clock then
    // are the checks of tick(), at least every 100 ms (the sleep hold waits for one). The first frame ends it (on_swap_queued).
    bool pongRests() {
        return (__atomic_load_n(&pong_rest, __ATOMIC_RELAXED) & 1) && !kicking && !transferred && !pongEarly && !vsyncWanted() &&
               !pendingSwapRequest() && PongDpu::early() && PongDpu::device.live() && PongLtpo::rests();
    }
    // vsyncNext is long past or one refresh away: the next tick is a full one, which finds the panel's edge before it shows anything.
    void pongResume() {
        if (!pongResting) return;
        pongResting = false;
        PongVsync::counts.resumes.add();
        if (vsyncTimer && !pongStopping) pongWake();
    }
    void armVsync() {
        if (pongFlipReady()) {
            pongResting = false;
            pongFlipSoon();
            return;
        }
        pongResume();
        if (!vsyncTimer || vsyncArmed || pongStopping) return;
        vsyncNext = mach_absolute_time() + vsyncInterval;
        pongWake();
        native_legacy_vsync_observed(0, vsyncHz);
    }
    void pongWake() {
        uint64_t at = vsyncNext;
        if (pongResting) {
            enum { RestMs = 100 };
            nanoseconds_to_absolutetime(RestMs * 1000000ull, &at);
            at += mach_absolute_time();
        }
        const IOReturn rc = vsyncTimer->wakeAtTime(at);
        vsyncArmed = rc == kIOReturnSuccess;
        if (rc) {
            PongVsync::counts.timerError.set(rc);
            PongVsync::counts.running.set(0);
            IOLog("pong-vsync: wakeAtTime failed rc=0x%x\n", rc);
        }
    }

    static void vsyncFired(OSObject *owner, IOTimerEventSource *sender) {
        auto d = static_cast<NativeLegacyDisplay *>(owner);
        if (d->vsyncTimer == sender && !d->pongStopping) d->vsyncTick();
    }

    bool pongReady(const OriginalLegacySwapRequest *r) {
        using namespace PongVsync;
        // Same predicate as slot 421 (ac2c688). The second word starts
        // with disabled layers and is updated by Legacy's fence callbacks.
        const unsigned need = word(r, kRequestMasks);
        const unsigned ready = word(r, kRequestMasks + 4);
        counts.head.set(id(r));
        counts.need.set(need);
        counts.ready.set(ready);
        if (need != ready || word(r, kRequestDropReasons) || !isValidated(r)) {
            counts.blocked.add();
            return false;
        }
        return true;
    }

    void pongVblank() {
        using namespace PongVsync;
        // note_vbl_ISR(ns) updates Legacy sequence, continuous time and
        // measured delta. The sender splits each u64 into low/high words.
        pong_vsync_note_vbl(this, 1000000000u / vsyncHz);
        counts.ticks.add();
        pongPoint(1, counts.ticks.get(), vsyncNext, pace.ageUs.get(), pace.periodUs.get());
        if (!vsyncWanted()) return;
        const uint64_t sequence = load<uint64_t>(this, 0x100);
        const uint64_t when = load<uint64_t>(this, 0x108);
        const uint64_t delta = load<uint64_t>(this, 0x110);
        native_legacy_vsync_notify(this, sequence, when, delta);
        native_legacy_vsync_observed(1, vsyncHz);
        if (counts.vblanks.add() == 1)
            IOLog("pong-vsync: first vblank sent seq=%llu time=%llu delta=%llu\n", sequence, when, delta);
    }
    // Keep the 60 Hz clock regular while this thread waits for the panel.
    static void pongNapped(void *owner) {
        auto d = static_cast<NativeLegacyDisplay *>(owner);
        if (d->pongStopping || !d->pongClockOn || !PongVsync::enabled() || mach_absolute_time() < d->vsyncNext) return;
        d->pongAdvance();
        d->pongVblank();
    }
    // One attempt at the head of the queue. True when a frame completed.
    bool pongKickHead() {
        using namespace PongVsync;
        const auto *head = pendingSwapRequest();
        if (!head || kicking || transferred || !pongReady(head)) return false;
        // Capture the queue delay while the validated request is live.
        // kickOnce can retire and free it. Only sample counters afterwards.
        const uint64_t queued = sinceValidated(head);
        const unsigned before = counts.completed.get();
        const uint64_t start = nowUs();
        PongDpu::device.gate = getWorkLoop();
        PongDpu::device.napper = this;
        PongDpu::device.onNap = pongNapped;
        kicking = true;
        kickOnce();
        kicking = false;
        if (counts.completed.get() == before) return false;
        const uint64_t work = nowUs() - start;
        counts.queueUs.add((unsigned)queued);
        counts.workUs.add((unsigned)work);
        const uint64_t total = queued + work;
        if (total > counts.maxUs.get())
            counts.maxUs.set(total > UINT32_MAX ? UINT32_MAX : (unsigned)total);
        counts.timed.add();
        return true;
    }

    void pongCompleteDpu(const OriginalLegacySwapRequest *request,IOMemoryDescriptor *mem,uint64_t bytes) {
        // The gate was open during the transfer. If the family cancelled this
        // swap meanwhile, never touch the request again. The next frame sees
        // a front it does not own and returns to the copied path.
        if (pendingSwapRequest() != request || !isValidated(request)) {
            PongVsync::counts.failed.add();
            IOLog("pong-vsync: swap gone during its flip\n");
            return;
        }
        pongPresented.invalidate();
        auto &front=PongDpu::device;
        // stop() also mirrors this slot into GOP before dropping shown.
        pongPresented.pid=front.slots[front.shown-1].pid;
        pongPresented.pitch=front.stride;
        if(PongSnap::load()==PongSnap::Armed && !gPanelBlanked)
            front.snapshot(pongPresented);
        noteScanTaken(request,mem);
        native_legacy_swap_stage(1);
        countFormat(5);
        shadowValid=false;
        transferred=true;
        native_legacy_transfer_observed(kIOReturnSuccess,request,bytes);
        pongPoint(6, PongVsync::counts.completed.get() + 1);
        // CoreAnimation starts the next frame one interval after the time given
        // here. That has to be a refresh of the panel, not the hand-over.
        uint64_t shownAt=mach_absolute_time();
        if(front.nextEdge && front.period) {
            uint64_t edge=front.nextEdge;
            for(unsigned i=0;i<16 && edge>shownAt;i++)edge-=front.period;
            // At 60 Hz the clock looks only at every second refresh.
            if(edge<=shownAt && shownAt-edge<2*front.period)shownAt=shownAt-edge<front.period?edge:edge+front.period;
        }
        finishTransfer(request,false,shownAt);
    }

    void vsyncTick() {
        using namespace PongVsync;
        if (pongEarly) {
            pongEarly = false;
            if (mach_absolute_time() < vsyncNext) {
                counts.early.add();
                const bool flipped = pongKickHead();
                if (pongStopping || !vsyncTimer) return;
                if (flipped && mach_absolute_time() < vsyncNext && pongFlipReady()) pongFlipSoon();
                else pongWake();
                return;
            }
        }
        // Stay armed throughout completion. Slot 411 can re-enter from
        // finishTransfer but must never run a second copy on the same tick.
        const bool on = enabled();
        if (primary && !ml_at_interrupt_context() && ml_get_interrupts_enabled())
            PongDpu::device.tick(bootMapping,on && logicalPM && fenceTimer);
        if (on != pongClockOn) {
            pongClockOn = on;
            if (pongSuppliedRequest) {
                OriginalLegacyStateRequest state = {0, on ? 1u : 0u, 1, 0, 1, {}};
                applyStateRequest(&state, false);
            }
            vsyncNext = mach_absolute_time();
            IOLog("pong-vsync: clock %s\n", on ? "on" : "off");
        }
        counts.running.set(on);
        const unsigned hz = native_legacy_refresh_hz();
        if (hz && hz != vsyncHz) {
            vsyncHz = hz;
            nanoseconds_to_absolutetime(1000000000ull / hz, &vsyncInterval);
            native_legacy_set_refresh_properties(this); // WindowServer reads it when it starts
            IOLog("pong-vsync: %u Hz\n", hz);
        }
        pace.hz.set(vsyncHz);
        power(this);
        listeners(this);
        // These IOService accessors read the actual, scheduled and
        // capability fields without taking the PM workloop gate.
        if (logicalPM) {
            const unsigned pm = getPowerState(), caps = currentCapability();
            if (counts.pmState.get() != pm || counts.pmCaps.get() != caps)
                IOLog("pong-vsync: PM state=%u caps=0x%x requested=%u powered=%u\n", pm, caps,
                      counts.request.get(), counts.powered.get());
            counts.pmState.set(pm);
            counts.pmWant.set(getDesiredPowerState());
            counts.pmCaps.set(caps);
            // Reissue only the device desire, once, after publication.
            // Leave real transitions (including OFF), pause and teardown alone.
            const unsigned tick = counts.ticks.get();
            if (on && tick % 60 == 0) {
                auto *root = getPMRootDomain();
                counts.pmRoot.set(root ? root->getPowerState() : 0);
                if (tick == 300)
                    IOLog("pong-vsync: PM root=%u maps=%u domain=0x%x state=%u want=%u calls=%u "
                          "hw=%u ctrl=%u panel=%u type1=%u\n", counts.pmRoot.get(), counts.pmMaps.get(),
                          counts.pmDom.get(), pm, counts.pmWant.get(), counts.pmCalls.get(),
                          word(this, 0x8c) & 1u, word(this, 0x21d4), word(this, 0x21d8),
                          (unsigned)subscribed(this, 1));
                if (tick >= 300 && !counts.pmRetry.get() && !pm && !caps && !counts.pmWant.get() &&
                    counts.plane.get() && counts.request.get() && counts.powered.get() &&
                    root && (root->currentCapability() & kIOPMPowerOn) && !counts.pmCalls.get()) {
                    counts.pmRetry.set(1);
                    const IOReturn rc = makeUsable();
                    if (rc) counts.pmError.set(rc);
                    IOLog("pong-vsync: PM makeUsable retry rc=0x%x\n", rc);
                }
            }
        }
        if (on) {
            pongVblank();
        }
        // On a switch to off, drain pre-existing work so waiters cannot
        // get stranded. New submissions see the original PM request state.
        // Move the clock on before the flip: pongNapped() emits any edge that
        // passes while this thread waits for the panel.
        const bool ahead = on && PongDpu::early() && PongDpu::device.live();
        if (ahead) pongAdvance();
        else pongUnlock();
        const bool flipped = pongKickHead();
        if (!pendingSwapRequest()) counts.head.set(0);
        const uint64_t now = mach_absolute_time();
        if (on) {
            report(nowUs());
            if (!ahead) vsyncNext += vsyncInterval;
            // After a confirmed edge, leave time for the producer, then
            // queue the next flush ahead of the following hardware edge.
            if (!ahead && PongDpu::device.confirmed && vsyncNext <= now + vsyncInterval/8)
                vsyncNext = now + vsyncInterval/3;
            if (ahead && vsyncNext <= now) pongAdvance();
            if (vsyncNext <= now) {
                const uint64_t late = (now - vsyncNext) / vsyncInterval + 1;
                vsyncNext += late * vsyncInterval;
                counts.missed.add((unsigned)late);
                native_legacy_vsync_observed(3, vsyncHz);
            }
        } else {
            vsyncNext = now + 6 * vsyncInterval;
        }
        if (pongStopping || !vsyncTimer) return;
        if (flipped && mach_absolute_time() < vsyncNext && pongFlipReady()) pongFlipSoon();
        else {
            const bool rests = on && ahead && !flipped && pongRests();
            if (rests && !pongResting) counts.rests.add();
            pongResting = rests;
            pongWake();
        }
    }
