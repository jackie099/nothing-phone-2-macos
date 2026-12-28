int main(){
 for(unsigned a:{P,P+0x14,P+0x24,P+0x30,P+0xa04}){
    handoff();ignoreHint=ignoreTbi=true;r[C+0x10]=0x60;wc=0x344;through(4);
    inject=a;simulateLog=true;
    uint64_t at=us;assert(!show(0));simulateLog=false;
    assert(stats.txn.get()==4 && !stats.flips.get() && stats.error.get()==18 && stats.reason.get()==18);
    assert(stats.restore.get()==1 && !stats.waitStep.get() && !stats.show.get() && !stats.armed.get());
    assert(stats.wrLine.get()==2412 && !stats.mmio.get() && us-at<42000);
    printf("PASS injected post-read mismatch at %x, %llu us with GOP undo, txn=4, phase=0, final reason=18\n",a,us-at);
    back();
 }
 handoff();ignoreHint=true;wc=0x344;through(4);
 noBusy=true;simulateLog=true;
 uint64_t at=us;assert(!show(0));simulateLog=false;
 assert(stats.restore.get()==2 && device.failed && us-at>=84000);
 printf("PASS no busy pulse through both waits, %llu us with failed restore\n",us-at);
}
