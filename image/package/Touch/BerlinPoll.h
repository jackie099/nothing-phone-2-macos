// SPDX-License-Identifier: BSD-2-Clause-Patent
// Inside Spi4::Gpi. One polling worker owns the rings and contact history.
// TLMM GPIO21 is active low. No AP interrupt controller programming.
struct PollStats {
  unsigned ticks, reads, empty, touch, other, bad, cleared, stale;
  uint64_t nextLog;
  bool loggedEvent;
};

static bool readEvent(PollStats &stats, Sender *sender, Inject::Gesture &gesture) {
  // Linux reads header + two points + checksum first. For >2 points
  // bytes 24..25 are part of the third point. Append at offset 26.
  uint8_t h[Berlin::EventBytes] = {};
  if (!nextPacket(report,26,h)) return false;
  ++stats.reads;
  bool valid=Berlin::checksum(h,8);
  unsigned count=h[2]&15, size=26;
  if (valid && (h[0]&0xc0)==0x80 && count>2 && count<=Berlin::MaxFingers) {
    unsigned extra=8*(count-2);
    if (!nextPacket(report+26,extra,h+26)) return false;
    size+=extra;
  }
  Berlin::Frame contacts = {};
  auto result=Berlin::decode(h,size,contacts);
  const char *kind;
  switch (result) {
    case Berlin::Touch: ++stats.touch; kind="touch"; break;
    case Berlin::Empty: ++stats.empty; kind="empty"; break;
    case Berlin::Other: ++stats.other; kind="other"; break;
    default: ++stats.bad; contacts.count=0; kind="invalid"; break;
  }
  uint64_t now=nowMs();
  if ((!sender || !sender->quiet) && (stats.reads==1 || (h[0] && (!stats.loggedEvent || now>=stats.nextLog)))) {
    note("pong-touch: IRQ header raw=%02x%02x%02x%02x%02x%02x%02x%02x status=%x count=%u checksum=%s kind=%s contacts=%u\n",
         h[0],h[1],h[2],h[3],h[4],h[5],h[6],h[7],h[0],count,valid?"OK":"invalid",kind,contacts.count);
    stats.loggedEvent=h[0]!=0;
    stats.nextLog=now+1000;
  }
  // goodix_berlin_irq: status zero is idle. Acknowledge nonzero
  // headers even on malformed data. Never execute firmware requests.
  if (!h[0]) return true;
  if (!nextPacket(report,0,nullptr)) return false;
  if (!stats.cleared++ && (!sender || !sender->quiet)) note("pong-touch: IRQ status clear addr=%x value=0 bytes=6 paired EOT\n",report);
  if (cancelled()) return false;
  if (result!=Berlin::Touch || !sender) return true;
  if (gesture.held && !contacts.count) return true;
  // Real contact takes priority. Lift before reusing even the same ID.
  if (contacts.count && !gesture.interrupt(*sender)) return false;
  return sender->submit(contacts);
}

static bool startInput() {
  if (!pong_hid_start()) return false;
  uint64_t start=nowMs();
  for (unsigned i=0; i<100 && !cancelled() && nowMs()-start<10000; ++i) {
    if (pong_hid_ready()) return true;
    IOSleep(100);
  }
  if (rawState()!=Cancelling && !shuttingDown()) {
    timedOut=true;
    note("pong-touch: HID service timeout step=217\n");
  }
  return false;
}

// Same RAM-only line writer as the SMP diagnostics. Unlike console
// traffic this does not refresh pong-quiet or the USB keepalive.
static void statusLine(const PollStats &s, const Sender &hid, uint64_t elapsed) {
  char line[320];
  snprintf(line,sizeof line,
           "pong-touch: IRQ minute ms=%llu ticks=%u GPIO21=%u falls=%u reads=%u empty=%u touch=%u other=%u bad=%u clears=%u reports=%u downs=%u lifts=%u active=%u stale=%u errors=%u\n",
           (unsigned long long)elapsed,s.ticks,TouchPower::level,TouchPower::falls,s.reads,s.empty,s.touch,
           s.other,s.bad,s.cleared,hid.sent,hid.downs,hid.lifts,hid.previous.count,s.stale,hid.errors);
  pong_smp_line(line);
}

static bool pollReports(bool requested, bool forever) {
  if (automatic) {
    if (cancelled()) return false;
    armDeadline(WaitingHid,25000); // two 5s matching calls plus 10s for the service
  }
  bool live=requested && !cancelled() && startInput();
  if (requested && !live) note("pong-touch: HID unavailable, diagnostic only\n");
  unsigned duration=live ? 60000 : 2000;
  forever=forever && live;
  if (automatic && forever && !cancelled()) armDeadline(FirstRead,5000);
  Sender sender = {};
  Inject::Gesture gesture;
  sender.quiet=forever;
  PollStats stats = {};
  bool ok=true;
  uint64_t wake=0; // next synced round, 0 = by the millisecond clock
  uint64_t start=nowMs(), next=start, summary=start+(forever ? 60000 : 5000), lastRead=start, lastTouch=start;
  constexpr unsigned IdleMs=32;
  if (forever)
    note("pong-touch: IRQ continuous GPIO21 low=120Hz idle=%ums probe=250ms HID=1 addr=%x stop=0\n",IdleMs,report);
  else note("pong-touch: IRQ poll GPIO21 falling/low target=120Hz duration=%ums HID=%u addr=%x\n",
       duration,unsigned(live),report);
  while (!cancelled() && (forever || nowMs()-start<duration)) {
    uint64_t now=nowMs();
    if (wake) {
      if (mach_absolute_time()<wake) { clock_delay_until(wake); continue; }
    } else if (now<next) { IOSleep(unsigned(next-now)); continue; }
    // 8,8,9 ms. Skip missed deadlines rather than queueing catch-up IO.
    unsigned falls=TouchPower::falls;
    if (!TouchPower::irqSample()) { ok=false; break; }
    ++stats.ticks;
    // No TLMM interrupt provider in this XNU board. Poll one GPIO
    // register slowly while high. A low sample gets immediate service.
    unsigned interval=forever && TouchPower::level ? IdleMs : (stats.ticks%3 ? 8 : 9);
    // For 3 s after a touch the next one is likely: look every 8 ms, so that a tap or a flick is not up to 32 ms late.
    if (interval==IdleMs && now-lastTouch<3000) interval=8;
    if (forever && gesture.busy()) interval=8;
    next+=interval;
    if (next<=now) next=now+interval;
    // Only while a finger is down, one arrives or a gesture runs.
    const uint64_t begun=mach_absolute_time();
    const bool mimic=gesture.busy() && __atomic_load_n(&pong_touch_mimic,__ATOMIC_RELAXED);
    const unsigned sentBefore=sender.sent;
    const uint64_t lead=mimic || (!gesture.held && sender.active()) ? __atomic_load_n(&pong_touch_lead,__ATOMIC_RELAXED) : 0;
    bool reading=false;
    if (!forever || (TouchPower::level && !sender.active() && !gesture.busy()) ||
        !pong_touch_synced(begun,lead,wake)) wake=0;
    // Snapshot at startup even on a quiet line. A held low is retried on
    // the next tick. A sparse high-line probe covers missed short pulses.
    if (!stats.reads || falls!=TouchPower::falls || !TouchPower::level || mimic ||
        (!gesture.held && sender.active()) || (now-lastRead>=250 && !gesture.busy())) {
      reading=true;
      unsigned beforeTouch=stats.touch;
      if (!readEvent(stats,live ? &sender : nullptr,gesture)) { ok=false; break; }
      if (forever && !__atomic_load_n(&inputReady,__ATOMIC_ACQUIRE)) {
        if (cancelled()) { ok=false; break; }
        if (stats.reads>stats.bad) {
          armDeadline(Continuous,0);
          __atomic_store_n(&inputReady,true,__ATOMIC_RELEASE);
        } else if (stats.reads>=16) {
          ok=block("no valid first report");
          break;
        }
      }
      lastRead=now;
      if (stats.touch!=beforeTouch) lastTouch=now;
      if (!gesture.held && sender.active() && now-lastTouch>=1000) {
        ++stats.stale;
        if (!forever) note("pong-touch: HID stale contacts, sending lifts\n");
        if (!sender.release()) { ok=false; break; }
      }
    }
    if (mimic) { // a finger costs a second transfer, the status clear
      uint8_t again[26];
      if (!nextPacket(report,26,again)) { ok=false; break; }
    }
    if (forever && pong_touch_input_ready()) gesture.tick(sender,nowMs());
    if (reading && sender.sent!=sentBefore && (mimic || sender.active())) {
      // Start of the round to report done, smoothed over 8 rounds. At most 5 ms.
      uint64_t took=mach_absolute_time()-begun, most;
      nanoseconds_to_absolutetime(5000000,&most);
      if (took>most) took=most;
      const uint64_t old=__atomic_load_n(&pong_touch_lead,__ATOMIC_RELAXED);
      __atomic_store_n(&pong_touch_lead,old ? old-old/8+took/8 : took,__ATOMIC_RELAXED);
    }
    if (live && !sender.flush()) { ok=false; break; }
    if (!wake && nowMs()>=next && !cancelled()) IOSleep(1);
    if (forever && now>=summary) {
      statusLine(stats,sender,now-start);
      summary=nowMs()+60000;
    } else if (!forever && now>=summary) {
      note("pong-touch: IRQ sample ticks=%u falls=%u reads=%u touch=%u bad=%u clears=%u reports=%u\n",
           stats.ticks,TouchPower::falls,stats.reads,stats.touch,stats.bad,stats.cleared,sender.sent);
      summary=now+5000;
    }
  }
  __atomic_store_n(&inputReady,false,__ATOMIC_RELEASE);
  if (forever) gesture.interrupt(sender);
  if (live && !sender.release()) ok=false;
  note("pong-touch: IRQ final ticks=%u ms=%llu GPIO21=%u falls=%u reads=%u empty=%u touch=%u other=%u bad=%u clears=%u HID=%u reports=%u errors=%u\n",
       stats.ticks,(unsigned long long)(nowMs()-start),TouchPower::level,TouchPower::falls,stats.reads,
       stats.empty,stats.touch,stats.other,stats.bad,stats.cleared,unsigned(live),sender.sent,sender.errors);
  return ok && (!requested || live);
}

static bool controller(const uint8_t *version) {
  if (!Berlin::versionValid(version)) return true;
  note("pong-touch: version checksum OK sum=%04x events=%x\n",Berlin::sum16(version,26),seen);
  bool forever=continuous();
  bool input=forever || __atomic_load_n(&state,__ATOMIC_ACQUIRE)==HidInput;
  if (seen!=3) {
    note("pong-touch: missing paired completion, version only\n");
    return !input;
  }
  // Leave verbose MMIO breadcrumbs and priority USB delivery to the
  // first DMA proof and retirement. Keep checks on every transaction.
  note("pong-touch: verified PID hex=%08x/%08x fw=%08x sensor=%u (LE) HID requested=%u\n",
       Berlin::le32(version+10),Berlin::le32(version+14),Berlin::le32(version+18),version[23],unsigned(input));
  polling=true;
  static uint8_t info[Berlin::MaxInfo];
  if (!nextPacket(Berlin::Info,2,info)) return false;
  unsigned n=Berlin::le16(info);
  note("pong-touch: IC_INFO length=%u addr=10070\n",n);
  if (n<91 || n>=Berlin::MaxInfo) return block("IC_INFO length");
  if (!nextPacket(Berlin::Info,n,info)) return false;
  Berlin::Panel panel = {};
  if (!Berlin::parseInfo(info,n,panel)) {
    note("pong-touch: IC_INFO invalid size=%u embedded=%u sum=%04x stored=%04x\n",
         n,Berlin::le16(info),Berlin::sum16(info,n-2),Berlin::le16(info+n-2));
    return block("IC_INFO checksum or layout");
  }
  note("pong-touch: IC_INFO size=%u checksum OK report=%x stored=%04x head=%u point=%u cfg=%08x rev=%u\n",
       n,panel.address,Berlin::le16(info+n-2),panel.header,panel.point,panel.config,info[10]);
  note("pong-touch: panel drv=%u sen=%u buttons=%u force=%u cmd=%x reply=%x state=%x buffer=%x frame=%x logical=%ux%u\n",
       info[28],info[29],info[30],info[31],panel.command,panel.reply,panel.state,panel.buffer,panel.frame,
       Berlin::Width,Berlin::Height);
  if (!Berlin::reportWindow(panel,n) || memcmp(version,"BERLIN",6) || memcmp(version+10,"9916R",5))
    return block("Berlin identity or report window");
  report=panel.address;
  note("pong-touch: IRQ GPIO21=%u falls=%u events=%x\n",TouchPower::level,TouchPower::falls,seen);
  return pollReports(input,forever);
}
