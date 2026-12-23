// SPDX-License-Identifier: BSD-2-Clause-Patent
// Shared by the two board archives. No mbuf, IORegistry call, wait, or
// borrowed DMA pointer crosses from one worker to the other.
#pragma once
namespace PongNet {
constexpr unsigned kMaxFrame = 1514, kSlots = 64;
constexpr unsigned kEnabled = 1u << 31, kSpeed = kEnabled - 1;
constexpr unsigned kHighRate = 10000000, kFullRate = 1000000;
struct Frame {
  uint64_t epoch;
  unsigned length;
  uint8_t data[kMaxFrame];
};
struct Queue {
  uint64_t write, read;
  Frame slots[kSlots];
};
struct State {
  // Upper half changes on cable and interface transitions. Low bits
  // carry the negotiated rate and the administrative enable bit.
  uint64_t state;
  Queue tx, rx;
  uint64_t txFrames, txBytes, txErrors, rxFrames, rxBytes, rxErrors;
  unsigned notified, requests, lastRequest, badBlocks, receivedBlocks;
};
extern State net;
static inline uint64_t current() { return __atomic_load_n(&net.state, __ATOMIC_ACQUIRE); }
static inline bool active(uint64_t state) { return (state & kEnabled) && (state & kSpeed); }
static inline void change(unsigned mask, unsigned value) {
  uint64_t old = current();
  do {
    if ((old & mask) == value) return;
    uint64_t next = ((old + (1ULL << 32)) & ~uint64_t(mask)) | value;
    if (__atomic_compare_exchange_n(&net.state, &old, next, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
  } while (true);
}
static inline void add(uint64_t &value, unsigned n = 1) {
  __atomic_fetch_add(&value, uint64_t(n), __ATOMIC_RELAXED);
}
// Multiple producers, one consumer per queue. Publish in slot order even
// if another CPU finishes its copy first. If preempted, the head producer
// can delay the queue but never block the USB worker. Every reservation
// must be committed, including a failed copy (length > kMaxFrame).
static inline Frame *reserve(Queue &q, uint64_t epoch) {
  uint64_t w = __atomic_load_n(&q.write, __ATOMIC_RELAXED);
  for (unsigned tries = 0; tries != 8; ++tries) {
    if (w - __atomic_load_n(&q.read, __ATOMIC_ACQUIRE) >= kSlots) return nullptr;
    if (__atomic_compare_exchange_n(&q.write, &w, w + 1, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
      Frame *f = &q.slots[w % kSlots];
      f->epoch = epoch;
      return f;
    }
  }
  return nullptr;
}
static inline void commit(Frame *f, unsigned length) {
  __atomic_store_n(&f->length, length, __ATOMIC_RELEASE);
}
static inline Frame *front(Queue &q, unsigned &length) {
  uint64_t r = __atomic_load_n(&q.read, __ATOMIC_RELAXED);
  Frame *f = &q.slots[r % kSlots];
  length = __atomic_load_n(&f->length, __ATOMIC_ACQUIRE);
  return length ? f : nullptr;
}
static inline void pop(Queue &q, Frame *f) {
  __atomic_store_n(&f->length, 0u, __ATOMIC_RELAXED);
  __atomic_fetch_add(&q.read, 1u, __ATOMIC_RELEASE);
}
} // namespace PongNet
