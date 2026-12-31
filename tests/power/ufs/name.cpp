// SPDX-License-Identifier: BSD-2-Clause-Patent
// RootVolumeName.h: only the right block of the right volume gets the name, and its checksum is right again.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "RootVolumeName.h"
#define CHECK(c, what) do { if (!(c)) { printf ("FAIL %s\n", what); exit (1); } } while (0)
using namespace volume_name;
// As APFS checks it: both sums over the whole block, the checksum last, are zero.
static bool good (const std::vector<uint8_t> &b)
{
  unsigned __int128 a = 0, c = 0;
  auto word = [&] (unsigned at) { uint32_t w; memcpy (&w, &b[at], 4); a += w; c += a; };
  for (unsigned at = 8; at < kBlockBytes; at += 4) word (at);
  word (0); word (4);
  return !(a % 0xffffffffu) && !(c % 0xffffffffu);
}
int main ()
{
  auto right = [] (const uint8_t *, uint8_t *d) { memcpy (d, kBlockSha, 32); return true; };
  auto other = [] (const uint8_t *, uint8_t *d) { memcpy (d, kBlockSha, 32); d[31] ^= 1; return true; };
  auto fails = [] (const uint8_t *, uint8_t *d) { memcpy (d, kBlockSha, 32); return false; };
  for (unsigned seed = 0; seed < 200; seed++) {
    srandom (seed);
    std::vector<uint8_t> was (kBlockBytes), now;
    for (auto &x : was) x = seed ? uint8_t (random ()) : 0xff;
    auto same = [&] (const char *window, uint64_t index, uint64_t length, auto sha) { now = was; return !apply (window, index, now.data (), length, sha) && now == was; };
    CHECK (same ("OS", kBlock, 4096, right) && same ("App", kBlock, 4096, right) && same ("SystemOS.vroot", kBlock, 4096, right), "another volume");
    CHECK (same ("SystemOS", kBlock - 1, 4096, right) && same ("SystemOS", kBlock + 1, 4096, right), "another block");
    CHECK (same ("SystemOS", kBlock, 512, right), "a part of a block");
    CHECK (same ("SystemOS", kBlock, 4096, other) && same ("SystemOS", kBlock, 4096, fails), "another content");
    now = was;
    CHECK (apply ("SystemOS", kBlock, now.data (), 4096, right), "the block");
    CHECK (!strcmp (reinterpret_cast<char *> (&now[kNameOffset]), "Macintosh HD"), "the name");
    for (unsigned at = kNameOffset + 12; at < kNameOffset + kNameBytes; at++) CHECK (!now[at], "nothing left of the old name");
    CHECK (!memcmp (&now[8], &was[8], kNameOffset - 8) && !memcmp (&now[kNameOffset + kNameBytes], &was[kNameOffset + kNameBytes], kBlockBytes - kNameOffset - kNameBytes), "nothing else");
    CHECK (good (now), "the checksum");
  }
  puts ("PASS name of the system volume");
}
