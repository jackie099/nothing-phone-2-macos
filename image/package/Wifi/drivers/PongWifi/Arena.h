// SPDX-License-Identifier: BSD-2-Clause-Patent
// IOVA a0000000 has one MSI page. A 12 KiB hole separates it from
// the 64 MiB pool. Only complete owned and wired XNU pages enter the pool.
constexpr uint64_t DmaBase=Iova+CpuPage;
constexpr unsigned Pages=ArenaBytes/CpuPage;
uint64_t physical[Pages];
static_assert(Iova==0xa0000000&&ArenaBytes==64*1024*1024&&TableBytes>=35*Leaf);
uint64_t entry(unsigned i) {
 if(i==2)return (tablePa+Leaf)|3;
 if(i>=512+256&&i<=512+288)return (tablePa+(i-512-256+2)*Leaf)|3;
 if(i<1024)return 0;
 unsigned page=i-1024;
 if(!page)return msiPa|(3ull<<53)|0xf43;
 if(page<4||page>=4+4*Pages)return 0;
 page-=4;
 return (physical[page/4]+(page%4)*Leaf)|(3ull<<53)|0xf43;
}
bool isolation() {
 if(!smmu.open(0x15000000,0x100000)||!survey(true))return fail("SMMU survey refused");
 if(!dmaOwned){
  if(IOMapper::gSystem||PAGE_SIZE!=CpuPage||!allocateArena())return fail("DMA arena unavailable");
  tables=buffer(TableBytes,&tablePa);msiPage=buffer(CpuPage,&msiPa);
  if(!tables||!msiPage)return fail("SMMU table/MSI allocation");
  for(unsigned i=0;i<Pages;i++) {
   IOByteCount span=0;
   auto pa=arena->getPhysicalSegment(i*CpuPage,&span,kIOMemoryMapperNone);
   if(!pa||(pa&(CpuPage-1))||span<CpuPage||pa>(1ull<<36)-CpuPage||!pmap_valid_page(ppnum_t(pa>>14)))
    return fail("DMA outside managed 36-bit RAM");
   physical[i]=pa;
  }
  clean(arenaVa,ArenaBytes);
  for(auto pa:physical)pmap_set_cache_attributes(ppnum_t(pa>>14),VM_WIMG_WCOMB);
  for(auto pa:physical)if((pmap_cache_attributes(ppnum_t(pa>>14))&VM_WIMG_MASK)!=VM_WIMG_WCOMB)
   return fail("16K WC cache policy");
 }
 auto pt=static_cast<uint64_t *>(tables->getBytesNoCopy());
 // A restart uses the same memory and finds the tables as they were.
 if(!dmaOwned)for(unsigned i=0;i<TableBytes/8;i++)pt[i]=entry(i);
 clean(pt,TableBytes);
 for(unsigned i=0;i<TableBytes/8;i++)if(pt[i]!=entry(i))return fail("table readback");
 if(!install())return fail("SMMU installation");
 dmaOwned=true;
 if(!quietBoot)IOLog("PongWifi: SID 1c01 slot=%u -> CB%u 64MiB 16K CPU / 4K S1 ready\n",slot,bank);
 return true;
}
