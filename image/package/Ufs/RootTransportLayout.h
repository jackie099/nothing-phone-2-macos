// board/package/Ufs/ alongside PongTransport.inc. From pong 3b0cf3e NativeUfs.
// SPDX-License-Identifier: BSD-2-Clause-Patent
enum : uint32_t {
  kUcdOffset = 4096,
  kRspOffset = 512,
  kPrdtOffset = 1024,
  kDataOffset = 8192,
  kLegacyMax = 131072,
  // Slot zero for discovery, the timing baseline and all FUA writes uses
  // the original command table and payload. Fast reads have private pages.
  kSlots = 32,
  kTableStride = 2048,
  kTables = kDataOffset + kLegacyMax,
  // Batched reads: 64 KiB of buffer for each command, always the same.
  kPayload = kTables + kSlots * kTableStride,
  kSlotBytes = 64U << 10,
  kReadBytes = kSlots * kSlotBytes,
  kDataMax = 1U << 20, // one request at most
  // Batched writes. Never the read payload: that one stays read-only for the CPU, this one is never written by the device.
  kWritePayload = kPayload + kReadBytes,
  kDmaBytes = kWritePayload + kDataMax,
};
