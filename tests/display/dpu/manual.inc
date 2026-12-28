static void manualTests(){
 ready();
 assert(stats.kicks.get()==3 && stats.done.get()==3 && r[AutoPort]==0x80000001);
 missPulse=true;assert(show(0));assert(r[AutoPort]==1 && stats.liveAuto.get()==1);
 unsigned frame=stats.frame.get();
 for(unsigned i=0;i<200;i++){IOSleep(20);device.tick(&boot,true);}
 assert(stats.frame.get()==frame && stats.ready.get()==4 && !stats.blocked.get());
 assert(show(1));step(0);back();assert(stats.kicks.get()==6 && stats.done.get()==6);
 puts("PASS PP0 done even with no sampled busy pulse, idle manual WS, GOP auto restart");
 for(auto [at,ch]:std::map<unsigned,Test>{{P,Size},{P+0x14,Address},{P+0x24,Row},{P+0x30,Format},{P+0xa04,Qseed}}) {
    ready();inject=at;simulateLog=true;assert(!show(0));simulateLog=false;
    assert(stats.error.get()==Latch && stats.reason.get()==Latch && stats.txn.get()==4 && !stats.flips.get());
    assert(stats.check.get()==ch && stats.checkOff.get()==at && ((stats.expect.get()^stats.seen.get())&~(at==P+0xa04?1u<<31:0u))==1);
    assert(stats.checkPhase.get()==8 && !stats.checkUndo.get() && stats.restore.get()==1);
    back();step(0);assert(stats.check.get()==ch);writes.clear();setTime(0);through(1);assert(!stats.check.get());
 }
 puts("PASS first post-readback failure survives rollback and ack, reset at survey");
 ready();oldPP=true;assert(!show(0));assert(stats.check.get()==PpClear && stats.restore.get()==1 && !stats.flips.get());back();
 ready();lostPP=true;assert(!show(0));assert(stats.check.get()==PpDone && device.failed && device.quarantine());
 assert(pong_panel_begin_dcs()==EBUSY && mem[0].wired);
 ready();stickyStart=true;assert(!show(0));assert(stats.check.get()==Start && device.failed);
 ready();stall=GoPort;assert(!show(0));assert(stats.check.get()==Write && stats.checkOff.get()==GoPort && device.failed);
 ready();stall=AutoPort;assert(!show(0));assert(stats.check.get()==Write && stats.restore.get()==1);back();
 ready();stall=TePort;assert(!show(0));assert(stats.check.get()==Write && stats.restore.get()==1);back();
 ready();stall=FlushPort;assert(!show(0));assert(stats.check.get()==Write && stats.restore.get()==1);back();
 puts("PASS stale PP0, absent PP0, start stuck or aborted, AUTO, TE and flush abort handling");
 ready();
 std::atomic<bool> go=false;
 std::thread panel([&]{
   for(int i=0;i<80;i++){
     assert(!pong_panel_begin_dcs());
     inDcs=true;go=true;
     while(!i && !stats.dpuWait.get())std::this_thread::yield(); // the first flip surely has to wait
     std::this_thread::sleep_for(std::chrono::microseconds(60));
     inDcs=false;pong_panel_end_dcs(true,true);
     std::this_thread::yield();
   }
 });
 while(!go)std::this_thread::yield();
 for(unsigned i=0;i<80;i++)assert(show(i%2));
 panel.join();step(0);back();
 assert(stats.dcs.get()==80 && stats.flips.get()==80 && stats.dpuWait.get());
 printf("PASS concurrent DCS vs 80 flips, panelWait=%u dpuWait=%u\n",stats.panelWait.get(),stats.dpuWait.get());
 ready();assert(show(0));assert(!pong_panel_begin_dcs());pong_panel_end_dcs(false,true);
 assert(!show(1));assert(stats.check.get()==Link && device.failed && stats.dcsError.get()==1);
}
