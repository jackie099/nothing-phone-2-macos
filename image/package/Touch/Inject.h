// SPDX-License-Identifier: BSD-2-Clause-Patent
// One writer reserves a static slot. Only the existing GPIO poller runs
// gestures, owns Sender or issues HID reports. No caller pointers cross over.
#pragma once
extern "C" bool pong_touch_input_ready(void);
namespace PongTouch::Inject {
enum Action { Down, Move, Up, Tap, Drag, Pair };
struct Command {
  Action action;
  unsigned x,y,toX,toY,ms;
  unsigned x2,y2,toX2,toY2; // Pair: the second finger
};
static bool parse(const char *s, Command &c) {
  if (!strcmp(s,"up")) { c.action=Up; return true; }
  if (!strncmp(s,"down ",5)) { c.action=Down; s+=5; }
  else if (!strncmp(s,"move ",5)) { c.action=Move; s+=5; }
  else if (!strncmp(s,"tap ",4)) { c.action=Tap; s+=4; }
  else if (!strncmp(s,"drag ",5)) { c.action=Drag; s+=5; }
  else if (!strncmp(s,"pair ",5)) { c.action=Pair; s+=5; }
  else return false;
  // pair X1 Y1 TO-X1 TO-Y1 X2 Y2 TO-X2 TO-Y2 MS
  unsigned *one[]={&c.x,&c.y,&c.toX,&c.toY,&c.ms}, *two[]={&c.x,&c.y,&c.toX,&c.toY,&c.x2,&c.y2,&c.toX2,&c.toY2,&c.ms};
  unsigned **fields=c.action==Pair ? two : one;
  const unsigned count=c.action==Pair ? 9 : c.action==Drag ? 5 : 2;
  for (unsigned i=0;i<count;++i) {
    if (i && *s++!=' ') return false;
    const unsigned limit=fields[i]==&c.ms ? 3000 : i&1 ? Berlin::Height-1 : Berlin::Width-1;
    if (*s<'0' || *s>'9') return false;
    unsigned v=0;
    do {
      v=v*10+unsigned(*s++-'0');
      if (v>limit) return false;
    } while (*s>='0' && *s<='9');
    *fields[i]=v;
  }
  return !*s && (count==2 || c.ms>=16);
}

enum State : unsigned { Free, Filling, Pending, Running, Abandoned, Done };
static unsigned state;
static Command cmd;
static int result;
static unsigned load() { return __atomic_load_n(&state,__ATOMIC_ACQUIRE); }
static void set(State s) { __atomic_store_n(&state,unsigned(s),__ATOMIC_RELEASE); }
static bool change(unsigned from, State to) {
  return __atomic_compare_exchange_n(&state,&from,unsigned(to),false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
}
extern "C" int pong_touch_inject(const char *text) {
  Command c={};
  if (!parse(text,c)) return EINVAL;
  if (!pong_touch_input_ready()) return ENXIO;
  if (!change(Free,Filling)) return EBUSY;
  cmd=c;
  set(Pending);
  for (unsigned i=0;i<(c.ms+750)/5 && load()!=Done;++i) IOSleep(5);
  // A late completion still belongs to us. An abandoned gesture is
  // released by the owner before it accepts another command.
  if (change(Pending,Free) || change(Running,Abandoned)) return ETIMEDOUT;
  int rc=result;
  set(Free);
  return rc;
}

struct Gesture {
  bool held=false, ending=false;
  uint64_t began=0, beganUs=0, next=0, expires=0;
  static uint64_t clockUs() {
    uint64_t ns=0;
    absolutetime_to_nanoseconds(mach_absolute_time(),&ns);
    return ns/1000;
  }
  bool busy() const { return held || load()!=Free; }
  void finish(int rc) {
    result=rc;
    if (!change(Running,Done)) set(Free); // Abandoned
  }
  bool lift(Sender &sender) {
    if (!held) return true;
    if (!sender.release()) return false;
    held=false;
    return true;
  }
  bool interrupt(Sender &sender) {
    if (!lift(sender)) return false;
    if (change(Pending,Running) || load()==Running || load()==Abandoned) finish(ECANCELED);
    return true;
  }
  void tick(Sender &sender, uint64_t now) {
    if (load()==Abandoned) { interrupt(sender); return; }
    if (now<next) return;
    if (held && now>=expires) { interrupt(sender); return; }
    bool first=change(Pending,Running);
    if (!first && load()!=Running) return;
    if (first) {
      if (!held && sender.active()) { finish(EBUSY); return; }
      if (held!=(cmd.action==Move || cmd.action==Up)) { finish(EINVAL); return; }
      began=now;
      beganUs=clockUs();
      ending=cmd.action==Up;
    }
    // The synced poll loop keeps the pace itself. 8 ms here made a move that came 1 ms late cost the next refresh its move.
    next=now+(__atomic_load_n(&pong_touch_hz,__ATOMIC_RELAXED)>=1000 ? 4 : 8);
    if (ending) {
      if (cmd.action==Tap && now-began<48) return;
      bool ok=lift(sender);
      if (!ok) expires=now;
      finish(ok?0:EIO);
      return;
    }
    Berlin::Frame frame={1,{{0,cmd.x,cmd.y}}};
    if (cmd.action==Drag || cmd.action==Pair) {
      const uint64_t all=cmd.ms*1000ull;
      uint64_t t=clockUs()-beganUs;
      if (t>all) t=all;
      const auto at=[all,t](unsigned from, unsigned to) { return unsigned((from*(all-t)+to*t)/all); };
      frame.point[0]={0,at(cmd.x,cmd.toX),at(cmd.y,cmd.toY)};
      if (cmd.action==Pair) {
        frame.count=2;
        frame.point[1]={1,at(cmd.x2,cmd.toX2),at(cmd.y2,cmd.toY2)};
      }
      ending=t==all;
    }
    if (!sender.submit(frame)) {
      expires=now;
      lift(sender);
      finish(EIO);
      return;
    }
    held=true;
    expires=now+2000;
    if (cmd.action==Tap) ending=true;
    if (cmd.action==Down || cmd.action==Move) finish(0);
  }
};
} // namespace PongTouch::Inject
