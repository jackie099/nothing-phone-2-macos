#ifdef parent_TEST
int main(){
 quirk();assert(stats.ready.get()==3);step(4);
 wc=0x344;simulateLog=true;assert(!show(0));simulateLog=false;
 assert(stats.error.get()==Wire && stats.reason.get()==Wire && stats.wireStep.get()==5);
 assert(!stats.attr.get() && !stats.flips.get() && stats.restore.get()==1 && stats.blocked.get()==1);
 back();puts("PASS dpu3 lazy RO mapping reproduces page=0 wire=5 err=20 reason=20 restore=1 blocked=1");
 handoff();through(4);lazy=false;wc=0x344;assert(show(0));step(0);back();
 puts("PASS dpu3 resident WC control can flip");
}
#endif
#ifdef stage_TEST
static void ready(){
 handoff();ignoreTbi=ignoreHint=true;r[C+0x10]=0x60;
 through(4);wc=0x344;
}
static void denied(Check check,unsigned stepNo,unsigned offset=0,unsigned error=Wire){
 assert(stats.error.get()==error && stats.reason.get()==Wire && stats.blocked.get());
 assert(stats.wireStep.get()==stepNo && stats.wireCheck.get()==check && stats.wireOff.get()==offset);
 assert(stats.restore.get()==1);back();
}
static void wireTests(){
 constexpr unsigned span=SpanOf, last=span-Page, lastCpu=last&~(CpuPage-1), hit=LengthOf/CpuPage;
 for(auto sample:{0x344u,0x744u})for(bool fault:{false,true}) {
   ready();lazy=fault;wc=sample;fragmented=true;
   simulateLog=fault && sample==0x344;
   assert(show(0));simulateLog=false;
   auto t=device.table;
   for(unsigned i=0;i<span/Page;i++)
     assert(t.slot(0)[i]==((mem[0].pa+i*Page+gap(i*Page))|0x60000000000ec3ull));
   for(unsigned i=0;i<4;i++)assert(t.slot(0)[span/Page+i]==(t.pa(Scratch+i)|Pte));
   for(unsigned i=span/Page+4;i<SlotBytes/Page;i++)assert(!t.slot(0)[i]);
   assert(stats.prePage.get()==(fault?0:sample) && stats.attr.get()==sample);
   assert(!stats.wireCheck.get() && !stats.wireStep.get() && lookups==span/Page);
   assert(show(1) && show(0) && stats.hits.get()==1 && pins==2 && lookups==span/Page*2+hit);
   assert(!unpins && mem[0].view.locked==LengthOf);step(0);back();
 }
 printf("PASS dpu4 lazy and resident high/low WC, %u fragmented 4K translations, %u wired 16K pages, OS NC RO/XN scan leaves, guards, hit and balanced release\n",span/Page,hit);
 for(unsigned off:{0u,Page,16384u,last})for(unsigned attr:{0u,0x44u,0x144u,0x244u,0x30cu,0x304u,0x340u,0x3ffu,0x7ffu}){
   ready();badOffset=off;otherAttr=attr;simulateLog=(off==last && attr==0x7ff);
   assert(!show(0));simulateLog=false;
   denied(attr?Attribute:Resident,5,off);
   assert(stats.wireGot.get()==(attr&PageMask) && stats.wireWant.get()==PageNeed);
   assert(stats.attr.get()==attr && !stats.flips.get() && pins==1);
   for(unsigned i=0;i<span/Page;i++)assert(!(device.table.slot(0)[i]&1));
   step(0);assert(!stats.blocked.get() && stats.wireOff.get()==off && stats.attr.get()==attr);
   if(off==last && attr==0x7ff){
      char buf[2048],want[80];int n=pong_dpu_format(buf,sizeof buf);
      snprintf(want,sizeof want,"wireCheck=attribute wireOff=%x wireGot=3ff wireWant=344",last);
      assert(n>0 && n<int(sizeof buf) && strstr(buf,want));
      printf("SIMULATED %s\n",buf);
   }
   writes.clear();setTime(0);step(1);assert(!stats.wireStep.get() && !stats.attr.get());step(0);
 }
 puts("PASS missing PTE, device, unmanaged, WB, mixed attr at first/interior/final leaf, no valid entry on failure, retained evidence and rearm");
 for(unsigned i=0;i<2;i++){
    ready();assert(show(0));
    auto *surface=i?&mem[0]:&mem[1];
    auto *desc=i?&mem[1]:&mem[0];
    assert(!device.present(&boot,surface,desc,FrameRow,LengthOf,Bgra,59,true));
    denied(i?Descriptor:Object,1);
 }
 for(auto pair:std::vector<std::pair<uint64_t,Check>>{{0,Segment},{MaxPa,Segment},{0x808000001,Segment},{0x900000000,TablesOverlap},{Gop,GopOverlap}}) {
    ready();mem[0].pa=pair.first;
    assert(!device.present(&boot,&mem[0],&mem[0],FrameRow,LengthOf,Bgra,59,true));denied(pair.second,4);assert(!pins);
 }
 ready();mem[0].view.length=SpanOf;
 assert(!device.present(&boot,&mem[0],&mem[0],FrameRow,SpanOf,Bgra,59,true));denied(Span,4);
 ready();assert(show(0));mem[1].pa=mem[0].pa+lastCpu;
 assert(!device.present(&boot,&mem[1],&mem[1],FrameRow,LengthOf,Bgra,59,true));denied(Overlap,6);
 ready();for(unsigned i=0;i<Slots;i++)assert(show(i));assert(!show(Slots));denied(Capacity,1);
 ready();statusValue=1;statusReads=500;assert(!show(0));denied(Tlb,7,0,CbTimeout);
 assert(stats.wireGot.get()==CbTimeout && stats.cbGotLo.get()==1 && stats.cbOff.get()==0x7f4);
 puts("PASS descriptor and surface identity, PA aperture/alignment, table and GOP exclusions, rounded bounds, cross-slot last-page alias, slot cap, sync timeout");
 ready();prepRC=0xe00002bd;assert(!show(0));denied(Prepare,2);
 ready();failMap=true;assert(!show(0));denied(Mapping,3);
 ready();misalign=true;assert(!show(0));denied(Alignment,3);
 ready();brokenSegment=true;assert(!show(0));denied(Segment,4,Bytes);
 ready();paUnmanaged=Page;assert(!show(0));denied(Managed,5,Page);assert(!pins);
 ready();wireRC=5;assert(!show(0));denied(ViewWire,5);assert(!pins && stats.wireGot.get()==5);
 ready();vaMismatch=last;assert(!show(0));denied(Backing,5,last);
 ready();abortOnce=C+0x38;assert(!show(0));denied(MairRead,5);
 ready();r[C+0x38]=0xffff;assert(!show(0));denied(MairValue,5);
 ready();stall=C+0x610;assert(!show(0));denied(Tlb,7,0,CbInvalidate);
 ready();assert(show(0) && show(0) && stats.repeats.get()==1 && stats.hits.get()==1);step(0);back();
 ready();assert(show(0));assert(show(1));badOffset=lastCpu;otherAttr=0x3ff;
 assert(!show(0));denied(Attribute,5,lastCpu);assert(stats.flips.get()==2 && !stats.hits.get());
 ready();assert(show(0));assert(show(1));vaMismatch=CpuPage;
 assert(!show(0));denied(Backing,5,CpuPage);
 puts("PASS pin, map, alignment, physical run, managed, wireRange, PA mismatch, MAIR, TLB, front, hit drift, restoration");
 ready();assert(show(0));unwireRC=3;step(0);
 assert(device.failed && stats.wireCheck.get()==ViewUnwire && stats.restore.get()==2 && stats.error.get()==Restore);
 assert(mem[0].wired && mem[0].view.locked && activeAddress==Gop && r[C]==0xe0);
 ready();unwireRC=2;wc=0x3ff;assert(!show(0));
 assert(stats.restore.get()==2 && stats.wireCheck.get()==Attribute && stats.wireGot.get()==0x3ff);
 ready();assert(show(0));stall=C;step(0);
 assert(stats.restore.get()==2 && pins==1 && !unpins && mem[0].wired && mem[0].view.locked);
 puts("PASS failed unwire and failed bank restore hold pins, first fault retained");
 memset(&stats,255,sizeof(stats));char buf[2048];int mx=0;
 for(unsigned i=0;i<=ViewUnwire+1;++i){stats.wireCheck.set(i);int n=pong_dpu_format(buf,sizeof buf);assert(n>0 && n<int(sizeof buf));if(n>mx)mx=n;}
 printf("PASS longest stats across check names %d bytes + NUL / 2048\n",mx);
}
#endif
