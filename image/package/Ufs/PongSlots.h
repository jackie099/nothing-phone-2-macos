// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "PongTurn.h"
// Who may use the controller, and which of its 32 commands. After UniXNU's ShengUfs: every request has commands and a buffer of its own, so many
// are on their way at once and nobody waits for somebody else's flash access.
//   * Commands are handed out in pairs, because two entries of the controller's list share one cache line, and this controller does not see the
//     CPU's caches: with one owner for each line, nobody can write an old copy back over the answer to another request.
//   * A request asks for as many pairs as it can use and takes the longest free run it can get. So a large one never waits until there is room
//     for all of it.
//   * Low and background work together get half of the pairs, background work alone a quarter. So an important request finds free ones at once,
//     even when a background program does not get the processor while it holds some.
//   * What cannot run beside others (the original one-command path in slot 0, queries, a change of the depth) takes everything: solo decides who is
//     next, then nobody gets new pairs until the last ones are back.
//   * Whoever waits lends its priority: to the one who has or wants everything, otherwise to the least urgent of those who have pairs.
struct PongSlots {
  enum : unsigned { Pairs=16, Classes=PongTurn::Classes, Urgent=PongTurn::Urgent, Low=PongTurn::Low, Background=PongTurn::Background };
  struct Grant {
    unsigned first=0, pairs=0, slots=0; // the commands 2*first to 2*first+slots-1
    uint32_t mask() const { return pairs ? (UINT32_MAX>>(32-2*pairs))<<2*first : 0; }
  };
  struct Wait { unsigned want; thread_t who; Wait *next; Grant got; bool done; thread_t to; }; // to: who has its priority meanwhile
  IOLock *lock=nullptr; // all of this, and the statistics (UfsTiming)
  PongTurn solo;
  bool draining=false;
  unsigned depth=0;     // how many commands may be used at all: 0 (only one after the other in slot 0), 1, 8 or 32
  uint32_t busy=0;      // pairs, not commands
  unsigned used[Classes]={}, passed[Classes]={};
  thread_t owner[Pairs]={}, whole=nullptr; // whole: who has everything, or waits for it with `draining`
  unsigned char kind[Pairs]={};            // the class of each owner
  Wait *head[Classes]={}, **tail[Classes]={};
  uint64_t waits=0;     // requests that found no free pair
  unsigned most=0;      // pairs in use at once

  bool make() { return (lock || (lock=IOLockAlloc())) && solo.make(); }
  unsigned limit() const { return (depth+1)/2; }
  Grant fit(unsigned want,unsigned c) const {
    unsigned room=limit();
    if (c!=Urgent) {
      const unsigned lesser=used[Low]+used[Background], half=room>1 ? room/2 : room, quarter=room>3 ? room/4 : half;
      room=half>lesser ? half-lesser : 0;
      if (c==Background) { const unsigned own=quarter>used[c] ? quarter-used[c] : 0; if (own<room) room=own; }
    }
    if (want>room) want=room;
    Grant best;
    for (unsigned at=0; want && at<limit();) {
      if (busy>>at&1) { ++at; continue; }
      unsigned n=1;
      while (n<want && at+n<limit() && !(busy>>(at+n)&1)) ++n;
      if (n>best.pairs || want==1) { best.first=at; best.pairs=n; } // small ones from the end, so that long runs stay free at the start
      at+=n;
    }
    best.slots=2*best.pairs<depth ? 2*best.pairs : best.pairs ? depth : 0;
    return best;
  }
  void own(const Grant &g,unsigned c,thread_t who) { // never with an empty grant
    for (unsigned p=0; p<g.pairs; ++p) { owner[g.first+p]=who; kind[g.first+p]=(unsigned char)c; }
    const uint32_t run=(UINT32_MAX>>(32-g.pairs))<<g.first;
    if (who) { busy|=run; used[c]+=g.pairs; } else { busy&=~run; used[c]-=g.pairs; }
    const unsigned now=used[Urgent]+used[Low]+used[Background];
    if (now>most) most=now;
  }
  // The least urgent owner: the one the processor may have left behind.
  thread_t last() const {
    unsigned at=Pairs;
    for (unsigned p=0; p<Pairs; ++p) if (busy>>p&1 && (at==Pairs || kind[p]>kind[at])) at=p;
    return at<Pairs ? owner[at] : nullptr;
  }
  // `from` has given back what it had: whoever has lent to it lends to somebody else. nullptr: everybody looks again.
  void lend(thread_t from) {
    const thread_t to=draining ? whole : last();
    for (Wait *w : head) for (; w; w=w->next) if (w->to!=to && (!from || w->to==from)) change_sleep_inheritor(w,w->to=to);
  }
  // Gives free pairs to those who wait: the most urgent first, after Patience times a less urgent one, in each class in the order they came.
  void serve() {
    if (draining) return;
    for (;;) {
      unsigned next=Classes;
      Grant g;
      for (unsigned c=0; c<Classes; ++c) if (head[c] && (next==Classes || passed[c]>=PongTurn::Patience)) {
        const Grant f=fit(head[c]->want,c);
        if (f.pairs || !depth) { next=c; g=f; }
      }
      if (next==Classes) return;
      for (unsigned c=0; c<Classes; ++c) passed[c]=c==next || !head[c] ? 0 : passed[c]+1;
      Wait *w=head[next];
      if (!(head[next]=w->next)) tail[next]=nullptr;
      if (g.pairs) own(g,next,w->who);
      w->got=g;
      w->done=true; // it lives on the stack of its thread, which now may go on once it has the lock
      wakeup_all_with_inheritor(w,THREAD_AWAKENED);
    }
  }
  // Nothing (pairs 0) only while the depth is 0.
  Grant take(unsigned want,unsigned c) {
    IOLockLock(lock);
    Wait w={want,current_thread(),nullptr,{},false,nullptr};
    bool behind=draining;
    for (unsigned k=0; k<=c; ++k) behind|=head[k]!=nullptr;
    if (!behind) w.got=fit(want,c);
    if (w.got.pairs) own(w.got,c,w.who);
    else if (depth) {
      ++waits;
      *(tail[c] ? tail[c] : &head[c])=&w;
      tail[c]=&w.next;
      w.to=draining ? whole : last();
      while (!w.done) lck_mtx_sleep_with_inheritor(IOLockGetMachLock(lock),LCK_SLEEP_DEFAULT,&w,w.to,THREAD_UNINT,0);
    }
    IOLockUnlock(lock);
    return w.got;
  }
  void give(const Grant &g,unsigned c) {
    IOLockLock(lock);
    own(g,c,nullptr);
    if (!draining) serve();
    else if (!busy) wakeup_all_with_inheritor(&draining,THREAD_AWAKENED);
    else change_sleep_inheritor(&draining,last());
    lend(current_thread());
    IOLockUnlock(lock);
  }
  void takeAll(unsigned c=Urgent) {
    solo.take(c);
    IOLockLock(lock);
    draining=true;
    whole=current_thread();
    lend(nullptr);
    while (busy) lck_mtx_sleep_with_inheritor(IOLockGetMachLock(lock),LCK_SLEEP_DEFAULT,&draining,last(),THREAD_UNINT,0);
    IOLockUnlock(lock);
  }
  void giveAll() {
    IOLockLock(lock);
    draining=false;
    whole=nullptr;
    serve();
    lend(current_thread());
    IOLockUnlock(lock);
    solo.give();
  }
  // Only for whoever has everything.
  void deepen(unsigned next) { IOLockLock(lock); depth=next; IOLockUnlock(lock); }
};
// Set by one request, seen by all others that are on their way.
struct PongFlag {
  bool v=false;
  operator bool() const { return __atomic_load_n(&v,__ATOMIC_ACQUIRE); }
  PongFlag &operator=(bool b) { __atomic_store_n(&v,b,__ATOMIC_RELEASE); return *this; }
};
