// SPDX-License-Identifier: BSD-2-Clause-Patent
// Startup is exclusive. Later only with gHost.slots.lock.
// The read-only clock sample is taken before transfer-list takeover.
struct UfsTiming {
  uint64_t reads, bytes, writes, batches, polls, wait, cache, setup;
  uint64_t pacedUs, writeWait, writeCache, writePrep, writePolls;
  uint64_t multi, large;
  uint32_t peak, seenPeak, errors, lastMask;
};
static UfsTiming ioTime;
static struct {
  uint32_t cfg[3], hz[3], sys1us, mib[8], valid, error;
  uint64_t wait[3], polls[3], cache[3], prep[3];
  unsigned samples;
} survey;
static unsigned readDepth; // 0 = one sector at a time, 1 = large PRDT, 8 / 32 = batched reads
static bool surveyReady;

// SM8475 gcc-sm8450.c parent map 3, 5-bit HID and 8-bit AXI M/N.
// A tunable PLL or fractional divider is ambiguous from CFG alone.
static uint32_t rcgHz(uint32_t cmd, uint32_t cfg, uint32_t branch) {
  if ((cmd & 1) || (cfg & 0x3000) || !(branch & 1) ||
      branch == ~0U || (branch >> 31)) return 0;
  unsigned source = (cfg >> 8) & 7, div = cfg & 31;
  unsigned parent = source == 0 ? 19200000 : source == 1 ? 600000000 :
                    source == 6 ? 300000000 : 0;
  return div ? 2 * parent / (div + 1) : parent;
}
template<class Read> static void sampleClocks(Read gcc) {
  const unsigned reg[] = {0x2c, 0x8c, 0x74}, branch[] = {0x18, 0x64, 0x6c};
  for (unsigned i=0; i<3; ++i) {
    const uint32_t cmd = gcc(reg[i]);
    survey.cfg[i] = gcc(reg[i]+4);
    survey.hz[i] = rcgHz(cmd | gcc(reg[i]),survey.cfg[i],gcc(branch[i]));
  }
}
// One command to the host's own side of the link: 1 reads an attribute, 2 sets it. 0 is a clean success, 1 to 255 the link's refusal, -1 an
// uncertain end. UIC completion is W1C. Never clear an error or start another command on an uncertain completion.
static int localDme(unsigned command, unsigned mib, uint32_t &value) {
  if (read32(gHost.hc,0x58) || read32(gHost.hc,0x78) ||
      !hostWaitRegister(0x30,8,8) || (read32(gHost.hc,0x20)&kUfsFatalStatus)) return -1;
  hostWrite(0x20,0x400);
  if (read32(gHost.hc,0x20)&(0x400|kUfsFatalStatus)) return -1;
  hostWrite(0x94,uint32_t(mib)<<16);
  hostWrite(0x98,0);
  hostWrite(0x9c,command==2 ? value : 0);
  hostWrite(0x90,command);
  if (!hostWaitRegister(0x20,0x400|kUfsFatalStatus,0x400)) return -1;
  const unsigned rc=read32(gHost.hc,0x98)&255;
  value=read32(gHost.hc,0x9c);
  hostWrite(0x20,0x400);
  return int(rc);
}
static bool sampleLink() {
  const uint16_t mib[] = {0x1561,0x1581,0x1560,0x1580,0x1568,0x1583,0x156a,0x1571};
  for (unsigned i=0; i<8; ++i) {
    const int rc=localDme(1,mib[i],survey.mib[i]);
    if (rc<0) return false;
    if (!rc) survey.valid|=1U<<i;
    else survey.error=(unsigned(mib[i])<<8)|unsigned(rc);
  }
  return !(read32(gHost.hc,0x20)&kUfsFatalStatus);
}
static const char *linkMode(unsigned mode) {
  return mode==1 || mode==4 ? "HS" : mode==2 || mode==5 ? "PWM" : "?";
}
static void accountTransfer(unsigned depth,unsigned bytes,unsigned polls,
                            uint64_t start,uint64_t clean,uint64_t cleaned,
                            uint64_t ring,uint64_t retired,uint64_t invalidated) {
  ioTime.batches++;
  ioTime.reads+=depth;
  ioTime.bytes+=bytes;
  if (depth>ioTime.peak) ioTime.peak=depth;
  if (depth>1) ++ioTime.multi;
  if (bytes==kDataMax && depth==1) ++ioTime.large;
  ioTime.polls+=polls;
  ioTime.setup+=clean-start+ring-cleaned;
  ioTime.wait+=retired-ring;
  ioTime.cache+=cleaned-clean+invalidated-retired;
}
