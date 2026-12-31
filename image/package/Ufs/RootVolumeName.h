// SPDX-License-Identifier: BSD-2-Clause-Patent
// The system volume reads as "Macintosh HD", as on a Mac. From OPPO-Pad-Mini-macOS-Release 9f465b0, Opd2515RootVolname.h.
//
// Apple names the SystemOS volume of each build after the cryptex, and "/" is that volume: the name is in Finder, Disk Utility and
// System Settings. The flash keeps what Apple made; NativeUfs.cpp changes the name in the copy that it hands to APFS, after the block has
// passed the check of the signed policy. The seal of the volume covers the file system tree, not this block, so it still mounts sealed.
// Only the one block of the one build below is changed, and only if its SHA-256 is the one written here. Another build keeps Apple's name.
// The includer provides memcmp, memcpy, memset and strcmp.
#pragma once
#include <stdint.h>

namespace volume_name {
constexpr char kWindow[] = "SystemOS", kName[] = "Macintosh HD";
constexpr uint32_t kBlockBytes = 4096, kNameOffset = 0x2C0, kNameBytes = 256;   // apfs_superblock_t.apfs_volname, APFS_VOLNAME_LEN
// 26C5035r: the volume superblock that the newest checkpoint's object map points at, in 4 KiB blocks of the window.
constexpr uint64_t kBlock = 107872;
constexpr uint8_t kBlockSha[32] = {
  0x00, 0x5b, 0x38, 0xb7, 0x08, 0x31, 0x8a, 0xb8, 0x56, 0x55, 0x48, 0x15, 0x9a, 0x99, 0x60, 0x19,
  0xed, 0xd7, 0xb9, 0x34, 0x4d, 0x23, 0x37, 0x95, 0xbd, 0x32, 0x49, 0x93, 0xc8, 0xea, 0xd3, 0x10};

// APFS object checksum: Fletcher-64 over the little-endian words after the first 8 bytes, which hold it.
inline uint64_t fletcher64 (const uint8_t *block)
{
  constexpr uint64_t kMod = 0xFFFFFFFFull;
  uint64_t sum1 = 0, sum2 = 0;
  for (uint32_t at = 8; at < kBlockBytes; at += 4) {
    const uint32_t word = uint32_t (block[at]) | uint32_t (block[at + 1]) << 8 | uint32_t (block[at + 2]) << 16 | uint32_t (block[at + 3]) << 24;
    sum1 = (sum1 + word) % kMod;
    sum2 = (sum2 + sum1) % kMod;
  }
  const uint64_t low = kMod - (sum1 + sum2) % kMod;
  return (kMod - (sum1 + low) % kMod) << 32 | low;
}

// One block that has passed its check. True: it is the one, and has the name and the checksum for it now.
template <typename Sha256>
inline bool apply (const char *window, uint64_t index, uint8_t *block, uint64_t length, Sha256 sha256)
{
  uint8_t digest[32];
  if (index != kBlock || length != kBlockBytes || strcmp (window, kWindow) || !sha256 (block, digest) ||
      memcmp (digest, kBlockSha, sizeof (digest))) return false;
  memset (block + kNameOffset, 0, kNameBytes);
  memcpy (block + kNameOffset, kName, sizeof (kName) - 1);
  const uint64_t sum = fletcher64 (block);
  for (unsigned i = 0; i < 8; ++i) block[i] = uint8_t (sum >> (8 * i));
  return true;
}
}  // namespace volume_name
