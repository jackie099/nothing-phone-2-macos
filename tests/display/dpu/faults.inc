static void quirk() {
 handoff();r[C+0x10]=0x60;ignoreHint=ignoreTbi=true;
 through(2);simulateLog=true;step(3);simulateLog=false;
}
#ifdef base_TEST
int main() {
 quirk();back();
 assert(stats.error.get()==Configure && stats.restore.get()==1 && stats.blocked.get());
 assert(stats.sctlr.get()==0xe0 && !stats.flips.get());
 puts("PASS simulated 0x38071 and 0x27 readbacks reproduce Configure=15, restore=1, blocked=1");
 handoff();through(2);stall=C+0x7f0;step(3);
 assert(stats.error.get()==Sync);back();
 puts("PASS simulated TLBSYNC failure reports 14");
}
#else
static void checkFailure(unsigned error,unsigned op,unsigned off) {
 assert(stats.error.get()==error && stats.cbWhy.get()==error && stats.cbOp.get()==op);
 assert(stats.cbOff.get()==off && stats.restore.get()==1 && !stats.cbUndo.get());
 assert(stats.blocked.get() && pong_dpu_request(1)==EBUSY);
 back();device.tick(&boot,true);assert(stats.blocked.get());
 step(0);assert(!stats.blocked.get() && !stats.error.get() && stats.cbWhy.get()==error);
 writes.clear();setTime(0);through(3);
 assert(!stats.cbWhy.get() && !stats.cbOff.get() && !stats.error.get());
 step(0);back();
}
static void faults() {
 quirk();
 assert(stats.ready.get()==3 && stats.sctlr.get()==0x27 && stats.cbEnable.get()==0x27);
 assert(stats.txn.get()==3 && !stats.error.get() && r[C+0x10]==0x38071);
 step(4);assert(show(0));device.tick(&boot,true);assert(show(1));step(0);back();
 assert(stats.cbEnable.get()==0x27 && r[C+0x10]==0x60);
 puts("PASS Cape 0x27 enabled, alias and GOP, two WS flips, strict restore, retained cbEnable");
 for(auto [off,e]:std::map<unsigned,Reason>{{0x10,CbTcr2},{0x30,CbTcr},{0x38,CbMair},
     {0x20,CbTtbr},{0x610,CbInvalidate},{0x7f0,CbSync},{0,CbSctlr}}) {
   handoff();through(2);stall=C+off;step(3);checkFailure(e,WriteAbort,off);
   if(off>=0x600)continue;
   handoff();through(2);abortAfterStore=C+off;step(3);
   checkFailure(e,ReadAbort,off);
   handoff();through(2);inject=C+off;flipMask=off==0x20?1ull<<61:1;
   step(3);
   uint64_t want=(uint64_t(stats.cbWantHi.get())<<32)|stats.cbWantLo.get();
   uint64_t got=(uint64_t(stats.cbGotHi.get())<<32)|stats.cbGotLo.get();
   assert((want^got)==flipMask);
   if(off==0x20){
     char line[2048];int n=pong_dpu_format(line,sizeof line);
     assert(n>0 && n<int(sizeof line) && strstr(line,"cbWant=2800000900000000 cbGot=0800000900000000"));
     printf("SIMULATED %s\n",line);
   }
   checkFailure(e,Mismatch,off);
   if(!off)continue;
   handoff();through(2);abortOnce=C+off;step(3);
   assert(stats.error.get()==e && stats.cbOp.get()==SaveRead && !stats.restore.get());
   step(0);assert(stats.blocked.get());
 }
 handoff();through(2);abortOnce=C+0x7f4;step(3);checkFailure(CbStatus,ReadAbort,0x7f4);
 handoff();through(2);statusValue=2;statusReads=1;step(3);checkFailure(CbStatus,Mismatch,0x7f4);
 handoff();through(2);statusValue=1;statusReads=500;step(3);
 assert(stats.cbGotLo.get()==1);checkFailure(CbTimeout,Busy,0x7f4);
 puts("PASS save/store/read failures, full-width TTBR, sync issue/status/timeout, rollback, explicit zero, retry");
 handoff();through(2);stall=C+0x30;abortAfterStore=C;step(3);
 assert(stats.cbWhy.get()==CbTcr && stats.cbOp.get()==WriteAbort && !stats.cbUndo.get());
 assert(stats.restore.get()==2 && stats.error.get()==Restore && device.failed);
 step(0);assert(stats.blocked.get() && pong_dpu_request(1)==EBUSY);
 handoff();through(3);inject=C;flipMask=0x1000;step(0);
 assert(stats.restore.get()==2 && stats.cbWhy.get()==CbSctlr && stats.cbUndo.get());
 step(0);assert(stats.blocked.get() && pong_dpu_request(1)==EBUSY);
 handoff();through(3);r[C]=0x27;device.tick(&boot,true);
 assert(stats.error.get()==Changed && stats.restore.get()==1);
 reset();ignoreHint=true;through(2);step(3);assert(stats.error.get()==CbSctlr);
 for(unsigned bit=0;bit<32;++bit)if(bit!=12){
   handoff();through(2);inject=C;flipMask=1ull<<bit;step(3);
   assert(stats.error.get()==CbSctlr && stats.cbGotLo.get()==(Enable^flipMask));back();
 }
 puts("PASS only Cape ASIDPNE differs, drift detected, first failure retained, strict restore and no rearm after quarantine");
 memset(&stats,255,sizeof(stats));char buf[2048];int n=pong_dpu_format(buf,sizeof buf);
 assert(n>0 && n<int(sizeof buf));printf("PASS maximum stats length %d bytes plus NUL\n",n);
}
#endif
