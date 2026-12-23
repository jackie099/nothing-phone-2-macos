// SPDX-License-Identifier: BSD-2-Clause-Patent
// Goodix GT9916 Berlin-D. Wire format from Linux goodix_berlin_{spi,core}.c.
// All fields are unaligned. Validate lengths before reading variable fields.
#pragma once

namespace Berlin {
constexpr unsigned Version = 0x10014, Info = 0x10070, MaxInfo = 1024;

constexpr unsigned MaxFingers = 10, Width = 1080, Height = 2412;
struct Point { unsigned id, x, y; };
struct Frame { unsigned count; Point point[MaxFingers]; };
enum Result { Empty, Invalid, Other, Touch };

constexpr unsigned EventBytes = 8 + 8*MaxFingers + 2;
struct Panel {
  unsigned config, command, reply, state, buffer, frame, address, header, point;
  unsigned cmdSize, replySize, stateSize, bufferSize, frameHeader;
};
static unsigned le16(const uint8_t *p) { return p[0] | unsigned(p[1]) << 8; }
static unsigned le32(const uint8_t *p) { return le16(p) | le16(p + 2) << 16; }

static unsigned sum16(const uint8_t *p, unsigned n) {
  unsigned sum = 0;
  for (unsigned i = 0; i < n; ++i) sum += p[i];
  return uint16_t(sum);
}
static bool checksum(const uint8_t *p, unsigned n) {
  return n>=2 && sum16(p,n-2) == le16(p + n - 2);
}

static bool versionValid(const uint8_t *v) {
  if (!checksum(v, 28)) return false;
  for (unsigned i = 0; i < 26; ++i)
    if (v[i] && v[i] != 255) return true;
  return false;
}

// Skip version, features, channel counts, then five counted LE16 arrays.
static bool parseInfo(const uint8_t *p, unsigned n, Panel &panel) {
  unsigned pos = 2 + 16 + 10 + 4;
  if (n < 91 || n >= MaxInfo || le16(p) != n || !checksum(p, n)) return false;
  for (unsigned i = 0; i < 5; ++i) {
    if (pos >= n - 2) return false;
    pos += 1 + 2 * p[pos];
  }
  if (pos + 52 > n - 2) return false;
  auto m = p + pos;
  panel = {le32(p+6), le32(m), le32(m+6), le32(m+12), le32(m+18),
           le32(m+24), le32(m+44), le16(m+48), le16(m+50),
           le16(m+4), le16(m+10), le16(m+16), le16(m+22), le16(m+28)};
  return true;
}
// Only the Berlin-D header/point format and this controller's RAM.
// Never write within the version/IC_INFO blocks or the control areas.
static bool separate(unsigned addr, unsigned base, unsigned len) {
  if (!base) return true;
  return addr<base ? base-addr>=EventBytes : addr!=base && addr-base>=len;
}
static bool reportWindow(const Panel &p, unsigned n) {
  unsigned addr = p.address;
  return p.header==8 && p.point==8 && addr >= Info+n && addr <= 0x20000-EventBytes &&
         separate(addr,p.command,p.cmdSize) && separate(addr,p.reply,p.replySize) &&
         separate(addr,p.state,p.stateSize) && separate(addr,p.buffer,p.bufferSize) &&
         separate(addr,p.frame,p.frameHeader);
}

static Result decode(const uint8_t *p, unsigned n, Frame &out) {
  out.count = 0;
  if (n < 8) return Invalid;
  if (!p[0]) return Empty;
  if (!checksum(p, 8)) return Invalid;
  if (!(p[0] & 0x80) || (p[0] & 0x40)) return Other;
  unsigned count = p[2] & 15;
  if (count > MaxFingers || (count && (n < 10 + count * 8 || !checksum(p + 8, count * 8 + 2))))
    return Invalid;
  unsigned seen = 0;
  for (unsigned i = 0; i < count; ++i) {
    const uint8_t *t = p + 8 + i * 8;
    unsigned type = t[0] & 15, id = t[0] >> 4;
    if (type == 1 || type == 3) continue; // stylus or hover
    unsigned x = le16(t + 2), y = le16(t + 4);
    if (id >= MaxFingers || seen & (1u << id) || x >= Width || y >= Height) return Invalid;
    seen |= 1u << id;
    out.point[out.count++] = {id, x, y};
  }
  return Touch;
}
} // namespace Berlin
