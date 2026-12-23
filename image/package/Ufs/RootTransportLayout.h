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
  kPayload = kTables + kSlots * kTableStride,
  kDataMax = 1U << 20,
  kPrdBytes = 256U << 10,
  // Batched writes. Never the read payload: that one stays read-only for the CPU, this one is never written by the device.
  kWritePayload = kPayload + kDataMax,
  kDmaBytes = kWritePayload + kDataMax,
};
