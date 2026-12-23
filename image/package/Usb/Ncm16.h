// SPDX-License-Identifier: BSD-2-Clause-Patent
// USB-IF NCM 1.0 mode (NCM rev 1.1 sections 3, 7, 9.2). Only NTB16,
// no CRC, Ethernet MTU 1500, align IP payloads and pointer tables to 4.
#pragma once
namespace Ncm16 {
constexpr unsigned kBlock = 16384, kMaxOut = 32, kMaxIn = 8;
constexpr unsigned kMac = 5;
constexpr uint8_t params[] = {
  28,0, 1,0, 0,64,0,0, 4,0, 0,0, 4,0, 0,0,
              0,64,0,0, 4,0, 0,0, 4,0, kMaxOut,0
};
static_assert(kBlock == 0x4000 && sizeof params == 28, "NTB parameters");
static inline unsigned get16(const volatile uint8_t *p) {
  return unsigned(p[0]) | (unsigned(p[1]) << 8);
}
static inline void put16(volatile uint8_t *p, unsigned v) {
  p[0] = uint8_t(v); p[1] = uint8_t(v >> 8);
}
static inline void put32(volatile uint8_t *p, unsigned v) {
  put16(p, v); put16(p + 2, v >> 16);
}
struct Span { unsigned at, size; };
static inline bool insert(Span *list, unsigned &n, unsigned at, unsigned size, unsigned limit) {
  if (at < 12 || at > limit || size > limit - at) return false;
  for (unsigned i = 0; i < n; ++i)
    if (at < list[i].at + list[i].size && list[i].at < at + size) return false;
  list[n++] = {at, size};
  return true;
}
// A bulk OUT may contain back-to-back NTBs. Check ranges against each
// NTH's own length. Overlaps (including cyclic NDP chains) are rejected.
static unsigned parse(const volatile uint8_t *p, unsigned size, Span *frames, unsigned &count, unsigned base) {
  using namespace PongNet;
  if (size < 12 || get16(p) != 0x434e || get16(p+2) != 0x484d || get16(p+4) != 12) return 0;
  unsigned end = get16(p+8), next = get16(p+10);
  if (end == 0 && size < kBlock) end = size;
  if (!next || end < 12 || end > size) return 0;
  Span used[2 * kMaxOut];
  unsigned n = 0, tables = 0;
  while (next) {
    if (++tables > kMaxOut || (next & 3) || next > end - 8) return 0;
    auto t = p + next;
    unsigned len = get16(t+4);
    if (get16(t) != 0x434e || get16(t+2) != 0x304d || len < 16 || (len & 3) ||
        !insert(used, n, next, len, end)) return 0;
    for (unsigned j = 8; ; j += 4) {
      if (j >= len) return 0;
      unsigned off = get16(t+j), bytes = get16(t+j+2);
      if (!off || !bytes) break;
      if (count == kMaxOut || bytes < 14 || bytes > kMaxFrame || !insert(used, n, off, bytes, end)) return 0;
      frames[count++] = {base + off, bytes};
    }
    next = get16(t+6);
  }
  return end;
}
// Bound total work per USB turn and validate before posting any frames.
// Accept a zero byte added by a host that avoids a terminating ZLP.
static bool receive(const volatile uint8_t *p, unsigned size) {
  using namespace PongNet;
  if (!size || size > kBlock) return false;
  Span frames[kMaxOut];
  unsigned count = 0, blocks = 0, at = 0;
  while (at < size) {
    if (++blocks > kMaxOut) return false;
    unsigned length = parse(p + at, size - at, frames, count, at);
    if (!length) return false;
    at += length;
    if (size - at == 1 && !p[at]) break;
  }
  uint64_t epoch = current();
  for (unsigned i = 0; i < count; ++i) {
    Span s = frames[i];
    Frame *f = active(epoch) ? reserve(net.rx, epoch) : nullptr;
    if (!f) { add(net.rxErrors); continue; }
    for (unsigned j = 0; j < s.size; ++j) f->data[j] = p[s.at+j];
    commit(f, s.size);
  }
  return true;
}
struct Batch { unsigned frames, bytes; };
// One NDP before all frames. Zero every padding byte including the gap
// after the terminator. Use a short final packet even for full-size frames.
static unsigned transmit(volatile uint8_t *p, unsigned limit, unsigned maxFrames,
                         unsigned packet, unsigned seq, Batch &batch) {
  using namespace PongNet;
  batch = {};
  unsigned end = 12 + 8 + 4 * (kMaxIn + 1);
  uint64_t epoch = current();
  for (unsigned tries = 0; tries < kSlots && batch.frames < kMaxIn; ++tries) {
    if (maxFrames && batch.frames == maxFrames) break;
    unsigned len;
    Frame *f = front(net.tx, len);
    if (!f) break;
    if (!active(epoch) || epoch != f->epoch || len < 14 || len > kMaxFrame) {
      if (len <= kMaxFrame) add(net.txErrors);
      pop(net.tx, f);
      continue;
    }
    unsigned start = ((end + 1) & ~3u) + 2;
    if (start + len >= limit) break;
    if (!batch.frames) {
      for (unsigned i = 0; i < end; ++i) p[i] = 0;
      put32(p, 0x484d434e); put16(p+4, 12); put16(p+6, seq);
      put16(p+10, 12); put32(p+12, 0x304d434e);
    }
    while (end < start) p[end++] = 0;
    put16(p + 20 + 4*batch.frames, start);
    put16(p + 22 + 4*batch.frames, len);
    for (unsigned j = 0; j < len; ++j) p[end++] = f->data[j];
    ++batch.frames;
    batch.bytes += len;
    pop(net.tx, f);
  }
  if (!batch.frames) return 0;
  if (!(end % packet) && end < limit) p[end++] = 0;
  put16(p+8, end);
  put16(p+16, 12 + 4*batch.frames);
  return end;
}
} // namespace Ncm16
