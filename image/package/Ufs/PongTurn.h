// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#ifdef KERNEL
#include <IOKit/IOLocks.h>
#include <kern/locks.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#endif
// Who uses the flash next. A plain lock goes to whoever asks first once it is free, and that is the program that has just given it back: four
// background readers kept an important 4 KB read waiting for up to 3.9 s. Here the holder hands its turn over: to the most urgent waiter, and
// after Patience times to a less urgent one. Whoever waits lends the holder its priority. The kernel relies on such an order: it stops slowing
// background programs down after each disk access (25 ms) once a disk says it knows priorities (pong_storage_priorities).
struct PongTurn {
  enum : unsigned { Urgent, Low, Background, Classes, Patience=8 };
  IOLock *lock=nullptr;
  thread_t holder=nullptr;
  unsigned waiting[Classes]={}, passed[Classes]={};

  // The four steps of IOStoragePriority: important and normal work both count as urgent.
  static unsigned of(unsigned priority) { return priority<128 ? Urgent : priority<192 ? Low : Background; }

  bool make() { return lock || (lock=IOLockAlloc()); }
  void take(unsigned c=Urgent) {
    IOLockLock(lock);
    if (holder) {
      ++waiting[c];
      do lck_mtx_sleep_with_inheritor(IOLockGetMachLock(lock),LCK_SLEEP_DEFAULT,&waiting[c],holder,THREAD_UNINT,0);
      while (holder!=current_thread());
    } else holder=current_thread();
    IOLockUnlock(lock);
  }
  void give() {
    IOLockLock(lock);
    unsigned next=Classes;
    for (unsigned c=0; c<Classes; ++c) if (waiting[c] && (next==Classes || passed[c]>=Patience)) next=c;
    thread_t woken=nullptr;
    if (next<Classes) {
      --waiting[next];
      for (unsigned c=0; c<Classes; ++c) passed[c]=c==next || !waiting[c] ? 0 : passed[c]+1;
      wakeup_one_with_inheritor(&waiting[next],THREAD_AWAKENED,LCK_WAKE_DEFAULT,&woken);
      for (unsigned c=0; c<Classes; ++c) if (c!=next && waiting[c]) change_sleep_inheritor(&waiting[c],woken);
    }
    holder=woken;
    IOLockUnlock(lock);
    if (woken) thread_deallocate(woken); // the reference of the wakeup; the thread itself is still in take()
  }
};
