// SPDX-License-Identifier: BSD-2-Clause-Patent
// The radio starts again after its firmware has stopped or a start has failed, at most three times until the next reboot. And after every deep
// sleep: without its clocks for minutes its firmware never answers again (15 minutes, 2026-12-30; one minute it survived). Linux does the same for
// this chip (ath11k_core_suspend_default: power down, and up again with the firmware loaded anew).
//
// finish() stays the only way down: no Linux code tears anything down, the endpoint loses reset, enable and clock, then its route through the
// SMMU. Only when the pins read back low and the route is gone does a new thread do once more what the first start did:
//   Linux      its variables, all in one section (build-pong-ath11k.py), get the values they had before the first start. Its heap is
//              given back: its only thread is gone, and the chip never had an address of it.
//   memory     the same 64 MiB, tables and MSI page. They are never freed. Without power and without a route nothing can write there.
//   Bluetooth  is on the same chip. At state 16 it ends its session and switches its half off, and it comes back at state 15, as after a
//              fault of its own. So the chip is as dark as before the first start, and coldLink() finds what it found then.
//   macOS      sees a lost access point. After the start a scan and "driver available" let it join as after a boot.
//
//   kern.pong_wifi_restart  how many are allowed, 0 to 3 (default). 0: state 11 at once. Boot argument pong-wifi-restart.
extern "C" {
extern char pong11_begin[] __asm("section$start$__DATA$__pong11"),pong11_end[] __asm("section$end$__DATA$__pong11");
extern unsigned nw_wifi_band,pong_wifi_restart;
}
constexpr unsigned Restarting=16,MostRestarts=3;
constexpr unsigned RestartSeconds[MostRestarts]={5,30,120};
unsigned restarts,sleeps;
unsigned asleep;           // the system goes to sleep: the chip off, and not on again before this is 0
unsigned planned16;        // state 16 is for a sleep, not after a fault
bool automaticStart;
uint8_t *linuxFirst;       // its variables before the first start
void worker(void *,wait_result_t);

size_t linuxBytes(){return size_t(pong11_end-pong11_begin);}
void keepLinux(){
 if(!linuxFirst&&(linuxFirst=static_cast<uint8_t *>(IOMallocData(linuxBytes()))))memcpy(linuxFirst,pong11_begin,linuxBytes());
}
void resetLinux(){
 // What was switched since then stays switched.
 unsigned *const kept[]={&nw_wifi_rekey,&nw_wifi_agg,&nw_wifi_fix,&nw_wifi_band};
 unsigned value[sizeof kept/sizeof *kept];
 for(unsigned i=0;i<sizeof kept/sizeof *kept;i++)value[i]=__atomic_load_n(kept[i],__ATOMIC_RELAXED);
 __asm__ volatile("":::"memory");   // The compiler does not know that the section holds these variables.
 memcpy(pong11_begin,linuxFirst,linuxBytes());
 __asm__ volatile("":::"memory");
 for(unsigned i=0;i<sizeof kept/sizeof *kept;i++)__atomic_store_n(kept[i],value[i],__ATOMIC_RELAXED);
}
// The dispatcher's own variables, as before the first start. Nothing asks for anything in state 16.
void forget(bool afterSleep){
 initDeadline=nextAttach=attachUntil=0;
 receiver=complete=autoData=manualData=false;
 joinRequest=enableData=attach=rescan=stats=0;
 retry={};
 pendingVectors=0;irqAt=nextCheck=hotUntil=0;idleAgain=0;
 const unsigned allowed=counter(&naps.allowed);
 naps=Idle{};naps.allow(allowed!=0);
 Air::again(afterSleep);
}
bool canRestart(){return !cancel()&&linuxFirst&&tlmm.v;}
bool mayRestart(){return canRestart()&&restarts<MostRestarts&&restarts<counter(&pong_wifi_restart);}
unsigned pad(unsigned p){return tlmm.r((p-80)*0x1000+4);}
// Both enable lines low at the pad, PERST# and the clock request driven low.
bool dark(){return !((pad(80)|pad(81))&3)&&!((pad(94)|pad(204))&2);}
[[noreturn]] void giveUp(bool failed,const char *why){
 log(3,why);
 Air::shutdown();
 state(failed?11:10);
 thread_terminate(current_thread());thread_block(THREAD_CONTINUE_NULL);__builtin_unreachable();
}
void restarter(void *planned,wait_result_t){
 const uint64_t from=planned?0:now()+RestartSeconds[restarts-1]*1000;
 // A voting request or a look at the SMMU needs the touch panel and the GPU settled: with the screen off this waits.
 while(counter(&asleep)||now()<from||!(automaticStart?autoGate()==AutoGate::OptIn:desktopReady())){
  if(cancel())giveUp(false,"restart cancelled");
  IOSleep(planned?100:500);
 }
 if(liveRoute&&!wifiRoute(false))giveUp(true,"no restart, route uncertain");
 for(unsigned i=0;;i++){
  {
   // Under the lease Bluetooth is not between two steps of its start, and at state 1 it does not begin one.
   WcnLease lease;
   if(lease.held&&dark()){__atomic_store_n(&phase,1u,__ATOMIC_RELEASE);break;}
  }
  if(cancel())giveUp(false,"restart cancelled");
  if(i>=100){
   IOLog("PongWifi: pins 80=%x 81=%x 94=%x 204=%x\n",pad(80),pad(81),pad(94),pad(204));
   giveUp(true,"no restart, the chip still has power");
  }
  IOSleep(100);
 }
 const unsigned kB=unsigned(freeWholeHeap()/1024);
 resetLinux();forget(planned!=nullptr);
 IOLog("PongWifi: restart %u, after sleep %u, pins 80=%x 81=%x 82=%x 94=%x 204=%x, %u kB of heap given back\n",
  restarts,sleeps,pad(80),pad(81),pad(82),pad(94),pad(204),kB);
 worker(automaticStart?&autoDisabled:nullptr,THREAD_AWAKENED);
}
// The last act of finish(). True: this thread must touch nothing any more.
bool startAgain(bool planned){
 if(planned){
  ++sleeps;
  IOLog("PongWifi: off for a sleep\n");
 }else{
  const unsigned seconds=RestartSeconds[restarts++];
  IOLog("PongWifi: restart %u of %u in %u s\n",restarts,MostRestarts,seconds);
 }
 thread_t t=nullptr;
 if(kernel_thread_start(restarter,planned?&asleep:nullptr,&t)!=KERN_SUCCESS)return false;
 thread_deallocate(t);
 return true;
}
