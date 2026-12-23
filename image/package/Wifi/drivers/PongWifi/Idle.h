// SPDX-License-Identifier: BSD-2-Clause-Patent
// How long the radio thread may rest while the link is up. It used to look at all rings every 2 ms because an interrupt might have got
// lost. Whether that happens can be seen: the rings lie in memory, so a ring that keeps an entry for longer than the radio holds back its
// interrupts (at most 0.26 ms, HAL_SRNG_INT_TIMER_THRESHOLD_*) without its vector having come has lost one. As long as that does not
// happen, the thread sleeps until an interrupt, a frame to send, or the next timer of the Linux driver. If it does, the old rhythm is back.
//
//   kern.pong_wifi_irq         1 like that (default), 0 look every 2 ms as before. Root, at any time. Boot argument pong-wifi-irq=0.
//   kern.pong_wifi_irq_status  sleeps or polls, how often a ring had an entry before its interrupt, and how often that never came
struct Idle {
 enum {Proof=8,GraceMs=4,Rest=100,TooLate=16,PauseMs=10000,ForgiveMs=600000};
 // Any thread: allowed. The rest belongs to the radio thread.
 unsigned allowed=1;
 unsigned proof=0,heard=0;                      // rounds with vectors of the rings, vectors since the last rest
 unsigned suspect=0,asked=0,ignored=0;          // vectors: entry seen first, entry left to the full look, entry nobody takes
 uint64_t suspectAt=0,pauseUntil=0,forgiveAt=0,lookAt=0;
 bool lookNow=false,looked=false;
 unsigned rests=0,polls=0,early=0,came=0,late=0,lost=0,lostBits=0;  // late: lost ones that are not forgiven yet

 void vectors(unsigned bits) {                  // 0 to 2 are the bus's own
  heard|=bits;
  if((bits&~7u)&&proof<Proof)++proof;
 }
 bool trusted(uint64_t t)const {
  return __atomic_load_n(&allowed,__ATOMIC_RELAXED)&&late<TooLate&&proof>=Proof&&t>=pauseUntil;
 }
 bool fullLook() {if(!lookNow)return false;lookNow=false;looked=true;return true;}
 // Everything is done. `waiting`: vectors whose ring has an entry, `old`: the old rhythm, `due`: ms until the next timer. 0: go round once more.
 unsigned rest(uint64_t t,unsigned waiting,unsigned old,unsigned due) {
  const unsigned rang=heard;heard=0;
  ignored&=waiting;
  if(looked) {
   looked=false;
   const unsigned taken=asked&~waiting&~rang;
   ignored|=asked&waiting;asked=0;
   if(taken) {
    ++lost;++late;lostBits|=taken;suspect=0;
    pauseUntil=t+(uint64_t(PauseMs)<<(late<8?late-1:7));forgiveAt=t+ForgiveMs;
    if(pauseUntil>forgiveAt)forgiveAt=pauseUntil;
   }
  }
  if(late&&late<TooLate&&t>=forgiveAt){--late;forgiveAt=t+ForgiveMs;}
  if(!trusted(t)){suspect=0;++polls;return old;}
  waiting&=~ignored;
  if(suspect&rang){++came;suspect=0;}
  if(!(suspect&=waiting)) {
   if(!waiting) {
    // Now nothing is hidden by the look at everything that is due anyway.
    if(t>=lookAt){lookAt=t+Rest;lookNow=true;return 0;}
    ++rests;
    if(lookAt-t<due)due=unsigned(lookAt-t);
    return due?due:1;
   }
   ++early;suspect=waiting;suspectAt=t;
  }else if(t-suspectAt>=GraceMs) {asked=suspect;suspect=0;lookNow=true;return 0;}
  return 1;
 }
 void leave() {suspect=asked=0;looked=lookNow=false;}
 void allow(bool on) {__atomic_store_n(&allowed,unsigned(on),__ATOMIC_RELAXED);}
 void again() {late=0;pauseUntil=0;}            // switched on by hand
};
