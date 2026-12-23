// SPDX-License-Identifier: BSD-2-Clause-Patent
// All slots belong to ONE read extent. A UTRD is half a cache line.
// Build the complete list while idle, publish one mask, drain the whole
// list, and only then touch the UTRDs. No shared dirty line at retirement.
// The single-owner lock excludes the FUA path and all other extents.
static_assert(kSlots*32<=kUcdOffset && kTableStride>=kPrdtOffset+4*16 &&
              !(kTables&127) && !(kPayload&4095) && kPrdBytes*4==kDataMax,
              "UTRL / UCD / PRDT / payload geometry");
struct ReadExtent {
  uint32_t first, blocks, slots;
  uint32_t start(unsigned i) const { return blocks*i/slots; }
  uint32_t size(unsigned i) const { return (start(i+1)-start(i))*pmos::sector; }
  uint32_t mask() const { return UINT32_MAX>>(32-slots); }
  uint32_t table(unsigned i) const { return kTables+i*kTableStride; }
  uint64_t payload(unsigned i) const { return gHost.phys+kPayload+start(i)*pmos::sector; }
  uint32_t entries(unsigned i) const { return (size(i)+kPrdBytes-1)/kPrdBytes; }
  uint32_t chunk(unsigned i, unsigned j) const {
    uint32_t left=size(i)-j*kPrdBytes;
    return left>kPrdBytes ? kPrdBytes : left;
  }
};
static void buildRead(const ReadExtent &e,unsigned i) {
  const unsigned count=e.size(i)/pmos::sector;
  uint8_t *u=gHost.virt+e.table(i);
  bzero(u,kPrdtOffset+e.entries(i)*16);
  u[0]=1;
  u[1]=0x40;
  u[3]=uint8_t(i);
  putBe32(u+12,e.size(i));
  u[16]=0x28;
  putBe32(u+18,e.first+e.start(i));
  u[23]=uint8_t(count>>8);
  u[24]=uint8_t(count);
  uint32_t *p=reinterpret_cast<uint32_t *>(u+kPrdtOffset);
  for (unsigned j=0; j<e.entries(i); ++j,p+=4) {
    const uint64_t pa=e.payload(i)+j*kPrdBytes;
    p[0]=uint32_t(pa);
    p[1]=uint32_t(pa>>32);
    p[2]=0;
    p[3]=e.chunk(i,j)-1;
  }
  uint32_t *w=reinterpret_cast<uint32_t *>(gHost.virt+32*i);
  const uint64_t pa=gHost.phys+e.table(i);
  w[0]=0x14000000U;
  w[1]=0;
  w[2]=15;
  w[3]=0;
  w[4]=uint32_t(pa);
  w[5]=uint32_t(pa>>32);
  w[6]=(512U>>2)|((kRspOffset>>2)<<16);
  w[7]=e.entries(i)|((kPrdtOffset>>2)<<16);
}
// Reconstruct the entire expected request from the authorized extent
// on BOTH passes. Only the checked tag may differ from slot zero.
static __attribute__((noinline)) void validateReads(const ReadExtent &e) {
  const uint8_t *base=gHost.virt+kTables;
  if (!gHost.ready || gHost.poisoned || gHost.writeLba ||
      gHost.blocks!=pmos::capacity || !pmos::readRange(0,e.first,e.blocks) ||
      !e.slots || e.slots>e.blocks || e.slots>(gRootDiagnostic.cap&31)+1)
    denyPacket("read extent",base);
  for (unsigned i=0;i<e.slots;++i) {
    const uint8_t *u=gHost.virt+e.table(i);
    const volatile uint8_t *dma=u;
    uint8_t request[32];
    for (unsigned j=0;j<32;++j) request[j]=dma[j];
    if (request[3]!=i) denyPacket("read tag",u);
    request[3]=0;
    if (request[0]!=1 || request[16]!=0x28 || pmos::be(request+18)!=e.first+e.start(i) ||
        !pmos::packetOK(request,2,e.size(i),true,0))
      denyPacket("read packet",u);
    const volatile uint32_t *w=reinterpret_cast<const volatile uint32_t *>(gHost.virt+32*i);
    if (w[0]!=0x14000000U || w[1] || w[2]!=15 || w[3] ||
        (uint64_t(w[5])<<32|w[4])!=gHost.phys+e.table(i) ||
        w[6]!=((512U>>2)|((kRspOffset>>2)<<16)) ||
        w[7]!=(e.entries(i)|((kPrdtOffset>>2)<<16)))
      denyPacket("read UTRD",u);
    const volatile uint32_t *p=reinterpret_cast<const volatile uint32_t *>(u+kPrdtOffset);
    for (unsigned j=0;j<e.entries(i);++j,p+=4)
      if ((uint64_t(p[1])<<32|p[0])!=e.payload(i)+j*kPrdBytes ||
          p[2] || p[3]!=e.chunk(i,j)-1) denyPacket("read PRDT",u);
  }
  if ((uint64_t(read32(gHost.hc,0x54))<<32|read32(gHost.hc,0x50))!=gHost.phys ||
      !(read32(gHost.hc,0x60)&1) || read32(gHost.hc,0x78) ||
      read32(gHost.hc,0x58) || (read32(gHost.hc,0x20)&kUfsFatalStatus))
    denyPacket("read doorbell",base);
}
static IOReturn batchError(IOReturn rc,unsigned ocs,unsigned slot) {
  ++ioTime.errors;
  gHost.poisoned=true;
  gHost.ready=false;
  IOLog("PONG_UFS batch failure rc=%x slot=%u ocs=%x mask=%x\n",
        unsigned(rc),slot,ocs,ioTime.lastMask);
  return recordTransport(rc,ocs);
}
static __attribute__((noinline)) IOReturn drainReads(const ReadExtent &e,
                                                     uint64_t deadline,unsigned &polls) {
  uint32_t seen=0,peak=0;
  for (;;) {
    uint32_t bits=read32(gHost.hc,0x58);
    if (bits && bits!=seen) {
      unsigned active=0;
      for (uint32_t b=bits;b;b&=b-1) ++active;
      if (active>peak) peak=active;
      if (peak>ioTime.seenPeak) ioTime.seenPeak=peak;
    }
    seen|=bits;
    gRootDiagnostic.dbSeen=seen;
    gRootDiagnostic.isSeen=read32(gHost.hc,0x20);
    gRootDiagnostic.polls=++polls;
    if ((bits&~e.mask()) || (gRootDiagnostic.isSeen&kUfsFatalStatus))
      return batchError(kIOReturnIOError,15,32);
    if (!bits) {
      cacheInvalidate(gHost.virt,(32*e.slots+63)&~63U);
      bool retired=true;
      for (unsigned i=0;i<e.slots;++i) {
        unsigned ocs=*reinterpret_cast<volatile uint32_t *>(gHost.virt+32*i+8)&255;
        if (ocs==15) retired=false;
        else if (ocs) return batchError(kIOReturnIOError,ocs,i);
      }
      if (retired) return kIOReturnSuccess;
    }
    if (polls>=1000000 || mach_absolute_time()>=deadline)
      return batchError(kIOReturnTimeout,15,32);
    if (polls>=16) {
      const unsigned us=polls<128 ? 1 : polls<512 ? 2 : 8;
      ioTime.pacedUs+=us;
      IODelay(us);
    }
  }
}
static __attribute__((noinline)) IOReturn readBatch(uint64_t lba,unsigned blocks,unsigned depth) {
  const uint64_t start=mach_absolute_time();
  if (!pmos::readRange(0,lba,blocks) || (depth!=1 && depth!=8 && depth!=32) ||
      depth>(gRootDiagnostic.cap&31)+1 || !gHost.ready || gHost.blocks!=pmos::capacity ||
      gHost.writeLba || !hostIdle()) return kIOReturnNotReady;
  const ReadExtent e={uint32_t(lba),blocks,blocks<depth ? 1U : depth};
  gRootDiagnostic.command+=e.slots;
  gRootDiagnostic.type=1;
  gRootDiagnostic.opcode=0x28;
  gRootDiagnostic.lun=0;
  gRootDiagnostic.lba=lba;
  gRootDiagnostic.scsi=0xffff;
  gRootDiagnostic.protocol=gRootDiagnostic.sense=gRootDiagnostic.residual=0;
  ioTime.lastMask=e.mask();
  for (unsigned i=0;i<e.slots;++i) buildRead(e,i);
  validateReads(e);
  const uint64_t clean=mach_absolute_time();
  cacheCivac(gHost.virt,(32*e.slots+63)&~63U);
  for (unsigned i=0;i<e.slots;++i)
    cacheCivac(gHost.virt+e.table(i),kPrdtOffset+e.entries(i)*16);
  // kPayload is CPU-read-only after initial clean. Writes have separate
  // storage. Invalidate after completion, never write back stale data.
  const uint64_t cleaned=mach_absolute_time();
  hostWrite(0x20,1);
  uint64_t deadline;
  clock_interval_to_deadline(1000000,kMicrosecondScale,&deadline);
  unsigned polls=0;
  const uint32_t mask=e.mask();
  validateReads(e);
  hostWrite(0x58,mask);
  const uint64_t ring=mach_absolute_time();
  IOReturn rc=drainReads(e,deadline,polls);
  const uint64_t retired=mach_absolute_time();
  if (rc!=kIOReturnSuccess) return rc;
  for (unsigned i=0;i<e.slots;++i) {
    const uint8_t *r=gHost.virt+e.table(i)+kRspOffset;
    cacheInvalidate(r,512);
    gRootDiagnostic.response=loadBe32(r);
    gRootDiagnostic.scsi=unsigned(r[6])<<8|r[7];
    gRootDiagnostic.residual=loadBe32(r+12);
    // Require a plain GOOD response, including no EHS, sense or residual.
    if (r[0]!=0x21 || r[1] || r[2] || r[3]!=i || gRootDiagnostic.scsi ||
        r[8] || r[10] || r[11] || gRootDiagnostic.residual)
      return batchError(kIOReturnIOError,0,i);
  }
  if (!hostIdle() || read32(gHost.smmu,0x48) || (read32(gHost.cb,0x58)&kSmmuFsrFault))
    return batchError(kIOReturnIOError,0,32);
  cacheInvalidate(gHost.virt+kPayload,blocks*pmos::sector);
  accountTransfer(e.slots,blocks*pmos::sector,polls,start,clean,cleaned,ring,retired,mach_absolute_time());
  gRootDiagnostic.result=gRootDiagnostic.ocs=0;
  return kIOReturnSuccess;
}
