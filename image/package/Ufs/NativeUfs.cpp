// board/package/Ufs/NativeUfs.cpp for the RO source storage archive ONLY.
// Adapted from ShengUfs 31f953f4 with d9cdb02 page fix. Keep this filename for late init.
// SPDX-License-Identifier: BSD-2-Clause-Patent
#if !NATIVE_UFS_SOURCE_API || !NATIVE_VERIFIED_BLOCK || !NATIVE_VERIFIED_POLICY_HANDOFF || !NATIVE_VERIFIED_BLOCK_MULTI_POLICY
#error Require source ABI and authenticated root policy handoff
#endif
#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/storage/IOBlockStorageDevice.h>
#include <IOKit/storage/IOStorageDeviceCharacteristics.h>
#include <IOKit/storage/IOStorageProtocolCharacteristics.h>
#include <libkern/crypto/sha2.h>
#include <vm/vm_kern.h>
#include <vm/vm_map.h>
/* Newer XNU keeps the kernel memory and map protection interfaces in these headers. */
#if __has_include(<vm/vm_kern_xnu.h>)
#include <vm/vm_kern_xnu.h>
#endif
#include <mach/mach_vm.h>
#include <sys/param.h>
#include "verified_root.h"
#include "VerifiedBlockPolicy.h"
extern "C" {
extern const struct vr_crypto vr_xnu_crypto;
extern const uint8_t verified_root_key[];
}
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSIterator.h>
#include <IOKit/IOBSD.h>
#include <kern/thread.h>
#include <kern/sched_prim.h>
#include <machine/machine_routines.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSString.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <kern/debug.h>
#include <sys/errno.h>
#include "PongTransport.inc"
extern "C" uintptr_t pong_dbg_ufs(void){return gHost.hc;}
#include "PongDataIO.inc"
extern "C" unsigned pong_ufs_depth(void);
namespace {
#include "RootLayout.h"
#include "RootWindowRead.h"
#include "RootVolumeName.h"
#include "VerifiedTableCache.h"
#include "RootPublication.h"
}
static bool gRootDiagnosticEnabled=true;
extern "C" {
void boot_progress_poll(void);
volatile uint32_t native_ufs_root_step = 0;
const char *volatile native_ufs_root_failure = nullptr;
}
class NativeUfs : public IOService {
  OSDeclareDefaultStructors(NativeUfs)
  bool startRoot(IOService *);
public:
  bool start(IOService *provider) override {
    unsigned enabled=0;
    return OSDynamicCast(IOPlatformExpertDevice,provider) &&
      PE_parse_boot_argn("native-ufs-root",&enabled,sizeof(enabled)) && enabled==1 &&
      startRoot(provider);
  }
};
OSDefineMetaClassAndStructors(NativeUfs, IOService)

static volatile uint64_t gWindowRequests = 0, gWindowBytes = 0, gWindowTicks = 0, gBounceWaits = 0, gBounceWaitTicks = 0;

// One read-only window of the root image as a block device: 512-byte sectors on top of 4096-byte
// UFS blocks, so the unchanged dmg disk images (GPT with 512-byte sectors) parse as they do on
// the virtio path.
class NativeUfsBlock : public IOBlockStorageDevice {
  OSDeclareDefaultStructors (NativeUfsBlock)
  uint64_t absolute = 0;      // byte offset of the window on LUN 0
  uint64_t bytes = 0;
  char label[32] = {};
  // Requests run concurrently, each with its own bounce buffer from the pool: a request verifies and copies the snapshot in its
  // own buffer, so no lock is held across the read, the integrity check or the copy (RootWindowRead.h).
  static constexpr unsigned kBounces = 8;
  uint8_t *bounces[kBounces] = {};
  uint32_t bounceFree = 0;
  IOLock *windowLock = nullptr;   // guards bounceFree
  bool online = false;
  uint8_t *takeBounce (unsigned urgency)
  {
    IOLockLock (windowLock);
    auto free = [&] { return urgency == PongTurn::Urgent ? bounceFree : bounceFree & (bounceFree - 1); };  // the last one is for urgent requests
    if (!free ()) {
      const uint64_t t0 = mach_absolute_time ();
      while (!free ()) IOLockSleep (windowLock, &bounceFree, THREAD_UNINT);
      __atomic_fetch_add (&gBounceWaits, 1, __ATOMIC_RELAXED);
      __atomic_fetch_add (&gBounceWaitTicks, mach_absolute_time () - t0, __ATOMIC_RELAXED);
    }
    const unsigned k = static_cast<unsigned> (__builtin_ctz (bounceFree));
    bounceFree &= ~(1U << k);
    IOLockUnlock (windowLock);
    return bounces[k];
  }
  void giveBounce (uint8_t *buffer)
  {
    IOLockLock (windowLock);
    for (unsigned k = 0; k < kBounces; ++k) if (bounces[k] == buffer) bounceFree |= 1U << k;
    IOLockWakeup (windowLock, &bounceFree, false);   // all of them: one buffer alone may not do for the first that wakes
    IOLockUnlock (windowLock);
  }
  struct vr_view verified = {};
  vm_offset_t verifiedStorage = 0;
  vm_size_t verifiedStorageBytes = 0;
  bool verifiedReady = false;          // the signed header (and its whole table) authenticated
  // Cached table mode (verified.hashes is null): page hashes and the cache index of a header-only policy.
  VrootTable table = {};
  vm_offset_t tableHashStorage = 0, tableIndexStorage = 0;
  vm_size_t tableHashBytes = 0, tableIndexBytes = 0;
  // SHA-384 of header, signature and table for the root authorization query, taken on its first use from a fresh read of the
  // table that is authenticated again against the signed header.
  uint8_t envelopeDigest[48] = {};
  volatile bool envelopeDigestReady = false;
  bool cachedEnvelopeDigest (uint8_t out[48]);
  bool configureVerification ();
  bool configureCachedTable (const uint8_t *manifest, uint64_t hashBytes);
public:
  bool authenticatesVolume (const char *uuid, uint8_t *manifestDigest = nullptr);
  bool signedVolumeUuid (char out[37]) const;
  const char *windowLabel () const { return label; }
  bool configure (const char *name, uint64_t absoluteOffset, uint64_t size);
  bool start (IOService *provider) override;
  void free () override;
  IOReturn doEjectMedia () override { return kIOReturnUnsupported; }
  IOReturn doFormatMedia (UInt64) override { return kIOReturnNotWritable; }
  UInt32 doGetFormatCapacities (UInt64 *, UInt32) const override { return 0; }
  char *getVendorString () override { return const_cast<char *> ("Native"); }
  char *getProductString () override { return label; }
  char *getRevisionString () override { return const_cast<char *> ("1.0"); }
  char *getAdditionalDeviceInfoString () override { return const_cast<char *> ("UFS LUN 0 pmos window, read-only"); }
  IOReturn reportBlockSize (UInt64 *value) override { *value = 512; return kIOReturnSuccess; }
  IOReturn reportEjectability (bool *value) override { *value = false; return kIOReturnSuccess; }
  IOReturn reportMaxValidBlock (UInt64 *value) override { *value = bytes / 512 - 1; return kIOReturnSuccess; }
  IOReturn reportMediaState (bool *present, bool *changed) override {
    *present = online; if (changed) *changed = false; return kIOReturnSuccess;
  }
  IOReturn reportRemovability (bool *value) override { *value = false; return kIOReturnSuccess; }
  IOReturn reportWriteProtection (bool *value) override { *value = true; return kIOReturnSuccess; }
  IOReturn doSynchronizeCache () override { return online ? kIOReturnSuccess : kIOReturnNotReady; }
  IOReturn doSynchronize (UInt64, UInt64, IOOptionBits) override { return doSynchronizeCache (); }
  IOReturn getWriteCacheState (bool *value) override { *value = false; return kIOReturnSuccess; }
  IOReturn setWriteCacheState (bool) override { return kIOReturnUnsupported; }
  IOReturn doAsyncReadWrite (IOMemoryDescriptor *, UInt64, UInt64, IOStorageAttributes *, IOStorageCompletion *) override;
};
OSDefineMetaClassAndStructors (NativeUfsBlock, IOBlockStorageDevice)

// The source runtime owns registration and attachment after IOStorageFamily
// has loaded. No second IOKit personality starts this service in that mode.
extern "C" IOService *native_ufs_source_create (void)
{
  return new NativeUfs;
}

extern "C" {
volatile uint32_t native_ufs_blocks_published = 0;
volatile uint64_t native_ufs_block_reads = 0;
volatile uint64_t native_ufs_block_failures = 0;
}

static char gRootDiagnosticText[2500];
static char gRootMediaText[1000];
// Passive diagnostic reader: cached software values only. It must remain safe
// when called from an IRQ while the transport is busy: no locks, allocations,
// MMIO reads, queue resets, or changes to the command/trust state. Fields can
// represent adjacent updates; this is explicitly not an atomic HW snapshot.
extern "C" void native_ufs_progress_text (char *out, size_t size)
{
  UfsRootDiagnostics sample = gRootDiagnostic;
  sample.published = native_ufs_blocks_published;
  sample.reads = native_ufs_block_reads;
  sample.failures = native_ufs_block_failures;
  formatUfsRootDiagnostics (out, size, sample, "cached values; not a new HW fault sample", "UFS CACHED SNAPSHOT");
}

static void rootDiagnosticFailure (const char *reason)
{
  // Kept even when the panic diagnostic is off, so the boot page can say why nothing was published.
  native_ufs_root_failure = reason;
  if (!gRootDiagnosticEnabled) return;
  gRootDiagnostic.published = native_ufs_blocks_published;
  gRootDiagnostic.reads = native_ufs_block_reads;
  gRootDiagnostic.failures = native_ufs_block_failures;
  formatUfsRootDiagnostics (gRootDiagnosticText, sizeof (gRootDiagnosticText), gRootDiagnostic, reason);
  strlcat (gRootDiagnosticText, gRootMediaText, sizeof (gRootDiagnosticText));
  panic ("%s", gRootDiagnosticText);
}

bool NativeUfsBlock::configure (const char *name, uint64_t absoluteOffset, uint64_t size)
{
  if (!name || !ufsWindowGeometry (absoluteOffset, size)) {
    return false;
  }
  strlcpy (label, name, sizeof (label));
  absolute = absoluteOffset;
  bytes = size;
  windowLock = IOLockAlloc ();
  if (!windowLock) return false;
  for (unsigned k = 0; k < kBounces; ++k) {
    bounces[k] = static_cast<uint8_t *> (IOMalloc (kDataMax));
    if (!bounces[k]) {
      if (!k) return false;
      break;
    }
    bounceFree |= 1U << k;
  }
  // Reads are served only after each 4096-byte integrity block verifies against the owner-signed
  // policy; without a matching policy the device is never published.
  return configureVerification ();
}

// Data objects of the root image (version 2 manifest), recorded by startRoot before windows are configured.
static RootWindow gRootObject[4];
static uint32_t gRootObjects;
static uint64_t gRootObjectBase;

volatile uint64_t native_ufs_verified_blocks = 0;

// The LUN 0 block of the root image object "<window>.vroot", the hash table of a header-only policy, whose size must be tableBytes.
static bool policyTableLba (const char *window, uint64_t tableBytes, uint64_t *lba)
{
  char name[32];
  if (snprintf (name, sizeof (name), "%s.vroot", window) >= static_cast<int> (sizeof (name))) return false;
  const RootWindow *object = nullptr;
  for (unsigned i = 0; i < gRootObjects; ++i)
    if (!strcmp (gRootObject[i].name, name)) object = &gRootObject[i];
  if (!object || object->size != tableBytes || ((gRootObjectBase + object->offset) & 4095)) return false;
  *lba = (gRootObjectBase + object->offset) / 4096;
  return true;
}

// Read the hash table of a header-only policy into `table`.
// The bytes are untrusted here; vr_open checks them against the digest in the signed header.
static bool readPolicyTable (const char *window, uint8_t *table, uint64_t tableBytes)
{
  uint64_t lba = 0, done = 0;
  if (!policyTableLba (window, tableBytes, &lba)) return false;
  while (done < tableBytes) {
    uint64_t left = tableBytes - done;
    uint32_t blocks = static_cast<uint32_t> (left >= kLegacyMax ? kLegacyMax / 4096 : (left + 4095) / 4096);
    if (hostRead4k (0, lba, blocks, gScratch) != kIOReturnSuccess) return false;
    uint64_t take = left < blocks * 4096ULL ? left : blocks * 4096ULL;
    memcpy (table + done, gScratch, take);
    done += take;
    lba += blocks;
  }
  return true;
}
// Time spent hashing/verifying and reading from the UFS transport, in generic-timer ticks (diagnostic only).
volatile uint64_t native_ufs_verify_ticks = 0, native_ufs_read_ticks = 0;
static inline uint64_t timerTicks (void) {return mach_absolute_time ();}
volatile uint32_t native_ufs_integrity_failures = 0;
namespace {
#include "ReadBatch.h"
}
#include "PongWriteIO.inc"
#include "PerfIO.inc"
#include "PongQuery.inc"
#include "PongRest.inc"

// Table pages of header-only policies are cached (VerifiedTableCache.h) unless native-vroot-cache=0, which keeps every
// window's whole table wired. native-vroot-cache=N sizes the cache shared by all windows in MiB (default 8, 2048 table pages,
// which cover 1 GiB of image). Each window's whole table is still read and authenticated at bring-up.
static VrootTableCache gVrootCache;
static IOLock *gVrootLock = nullptr;
static uint32_t gVrootCacheMiB = 8;
static bool gVrootCacheParsed = false;
volatile uint64_t native_ufs_vroot_wired_bytes = 0;   // wired bytes of policies, tables, page hashes, index and cache
struct VrootKernelOps {
  void lock () { IOLockLock (gVrootLock); }
  void unlock () { IOLockUnlock (gVrootLock); }
  void sleep (void *event) { IOLockSleep (gVrootLock, event, THREAD_UNINT); }
  void wakeup (void *event) { IOLockWakeup (gVrootLock, event, false); }
  // Straight to the transport: the table object is not a window, so this read never needs a verified read or an allocation.
  bool readPage (const VrootTable &table, uint64_t page, void *dst) {
    return (pong_ufs_depth () ? windowRead (table.firstLba + page, 1, dst, PongTurn::Urgent) : hostRead4k (0, table.firstLba + page, 1, dst)) == kIOReturnSuccess;
  }
  bool sha256 (const void *data, size_t bytes, uint8_t out[32]) { return vr_xnu_crypto.sha256 (data, bytes, out) != 0; }
};

static bool vrootCacheWanted ()
{
  if (!gVrootCacheParsed) {
    uint32_t mib = 0;
    if (PE_parse_boot_argn ("native-vroot-cache", &mib, sizeof (mib))) gVrootCacheMiB = mib;
    gVrootCacheParsed = true;
  }
  return gVrootCacheMiB != 0;
}

// Allocated once, before the first window is published, and kept: a fill never allocates.
static bool vrootCacheReady ()
{
  if (gVrootCache.count) return true;
  if (gVrootCacheMiB > UINT32_MAX / 256) return false;
  const uint32_t count = gVrootCacheMiB * 256;
  const vm_size_t pageBytes = static_cast<vm_size_t> (count) * 4096;
  const vm_size_t entryBytes = round_page (static_cast<vm_size_t> (count) * sizeof (VrootCacheEntry));
  vm_offset_t pages = 0, entries = 0;
  if (!gVrootLock && !(gVrootLock = IOLockAlloc ())) return false;
  if (kmem_alloc (kernel_map, &pages, pageBytes, static_cast<kma_flags_t> (KMA_KOBJECT | KMA_DATA),
                  VM_KERN_MEMORY_SECURITY) != KERN_SUCCESS) return false;
  if (kmem_alloc (kernel_map, &entries, entryBytes, static_cast<kma_flags_t> (KMA_KOBJECT | KMA_ZERO),
                  VM_KERN_MEMORY_SECURITY) != KERN_SUCCESS) {
    kmem_free (kernel_map, pages, pageBytes);
    return false;
  }
  gVrootCache.pages = reinterpret_cast<uint8_t *> (pages);
  gVrootCache.entries = reinterpret_cast<VrootCacheEntry *> (entries);
  gVrootCache.count = count;
  __atomic_fetch_add (&native_ufs_vroot_wired_bytes, pageBytes + entryBytes, __ATOMIC_RELAXED);
  return true;
}

// Read the table object at `lba` in pieces through `buffer` (kLegacyMax bytes) and hash it as a whole into `whole` (the digest the
// signed header carries, as vr_open checks it). Optionally hash each 4096-byte page into `pageHashes` and the policy envelope
// (signed header `header`, then the table) into `envelope`. Every digest is taken from the same bytes of one read.
static bool hashPolicyTable (uint64_t lba, uint64_t hashBytes, uint8_t *buffer, uint8_t *pageHashes,
                             const uint8_t *header, uint8_t whole[32], uint8_t *envelope = nullptr)
{
  SHA256_CTX table;
  SHA384_CTX outer;
  SHA256_Init (&table);
  if (envelope) {
    SHA384_Init (&outer);
    SHA384_Update (&outer, header, VR_HEADER_BYTES + VR_SIGNATURE_BYTES);
  }
  for (uint64_t done = 0, page = 0; done < hashBytes;) {
    const uint64_t left = hashBytes - done;
    const uint32_t blocks = static_cast<uint32_t> (left >= kLegacyMax ? kLegacyMax / 4096 : (left + 4095) / 4096);
    if (hostRead4k (0, lba, blocks, buffer) != kIOReturnSuccess) return false;
    const uint64_t take = left < blocks * 4096ULL ? left : blocks * 4096ULL;
    SHA256_Update (&table, buffer, take);
    if (envelope) SHA384_Update (&outer, buffer, take);
    for (uint64_t at = 0; pageHashes && at < take; at += 4096, ++page) {
      const uint64_t length = take - at < 4096 ? take - at : 4096;
      if (!vr_xnu_crypto.sha256 (buffer + at, static_cast<size_t> (length), pageHashes + page * 32)) return false;
    }
    done += take;
    lba += blocks;
  }
  SHA256_Final (whole, &table);
  if (envelope) SHA384_Final (envelope, &outer);
  return true;
}

// A header-only policy without its whole table in memory: the signed header is authenticated and the table object is read
// once, hashed as a whole and page by page; a page hash is kept only if the whole table matches the signed digest.
bool NativeUfsBlock::configureCachedTable (const uint8_t *manifest, uint64_t hashBytes)
{
  constexpr size_t kSigned = VR_HEADER_BYTES + VR_SIGNATURE_BYTES;
  static_assert (kSigned + VR_KEY_BYTES <= 4096, "header, signature and key share one page");
  gRootDiagnostic.stage = "policy allocation";
  verifiedStorageBytes = round_page (static_cast<vm_size_t> (4096));
  if (kmem_alloc (kernel_map, &verifiedStorage, verifiedStorageBytes,
                  static_cast<kma_flags_t> (KMA_KOBJECT | KMA_DATA | KMA_ZERO), VM_KERN_MEMORY_SECURITY) != KERN_SUCCESS) {
    verifiedStorage = 0;
    return false;
  }
  __atomic_fetch_add (&native_ufs_vroot_wired_bytes, verifiedStorageBytes, __ATOMIC_RELAXED);
  uint8_t *header = reinterpret_cast<uint8_t *> (verifiedStorage);
  uint8_t *key = header + 4096 - VR_KEY_BYTES;
  memcpy (header, manifest, kSigned);
  memcpy (key, verified_root_key, VR_KEY_BYTES);
  gRootDiagnostic.stage = "policy read-only protection";
  if (mach_vm_protect (kernel_map, verifiedStorage, verifiedStorageBytes, TRUE, VM_PROT_READ) != KERN_SUCCESS) return false;
  gRootDiagnostic.stage = "owner signature";
  int status = vr_open_header (header, kSigned, key, 1, &vr_xnu_crypto, &verified);
  gRootDiagnostic.verify = static_cast<uint32_t> (status);
  if (status != VR_OK || verified.image_bytes != bytes || verified.block_count * 32 != hashBytes) return false;

  gRootDiagnostic.stage = "policy table object";
  uint64_t lba = 0;
  if (!policyTableLba (label, hashBytes, &lba)) return false;
  const uint64_t pages = (hashBytes + 4095) / 4096;
  tableHashBytes = round_page (static_cast<vm_size_t> (pages * 32));
  tableIndexBytes = round_page (static_cast<vm_size_t> (pages * sizeof (uint32_t)));
  gRootDiagnostic.stage = "policy page hash allocation";
  if (kmem_alloc (kernel_map, &tableHashStorage, tableHashBytes, static_cast<kma_flags_t> (KMA_KOBJECT | KMA_DATA),
                  VM_KERN_MEMORY_SECURITY) != KERN_SUCCESS) {
    tableHashStorage = 0;
    return false;
  }
  __atomic_fetch_add (&native_ufs_vroot_wired_bytes, tableHashBytes, __ATOMIC_RELAXED);
  if (kmem_alloc (kernel_map, &tableIndexStorage, tableIndexBytes, static_cast<kma_flags_t> (KMA_KOBJECT | KMA_DATA | KMA_ZERO),
                  VM_KERN_MEMORY_SECURITY) != KERN_SUCCESS) {
    tableIndexStorage = 0;
    return false;
  }
  __atomic_fetch_add (&native_ufs_vroot_wired_bytes, tableIndexBytes, __ATOMIC_RELAXED);

  gRootDiagnostic.stage = "policy table object read";
  uint8_t *pageHashes = reinterpret_cast<uint8_t *> (tableHashStorage);
  uint8_t digest[32];
  if (!hashPolicyTable (lba, hashBytes, gScratch, pageHashes, nullptr, digest)) return false;
  gRootDiagnostic.stage = "owner signature and hash table";
  if (!vrootSame (digest, header + 88, 32)) {
    gRootDiagnostic.verify = VR_HASH_TABLE;
    return false;
  }
  gRootDiagnostic.stage = "policy read-only protection";
  if (mach_vm_protect (kernel_map, tableHashStorage, tableHashBytes, TRUE, VM_PROT_READ) != KERN_SUCCESS) return false;
  gRootDiagnostic.stage = "policy table cache allocation";
  if (!vrootCacheReady ()) return false;
  table.pageHashes = pageHashes;
  table.where = reinterpret_cast<uint32_t *> (tableIndexStorage);
  table.tableBytes = hashBytes;
  table.pages = pages;
  table.firstLba = lba;
  verifiedReady = true;
  return true;
}

bool NativeUfsBlock::configureVerification ()
{
  gRootDiagnostic.stage = "policy selection";
  gRootDiagnostic.windowBytes = bytes;
  gRootDiagnostic.policyCount = verified_root_policy_count;
  gRootDiagnostic.verify = 0xffffffff;
  // Select the one policy whose signed image size equals this window; two matches are refused.
  const uint8_t *manifest = nullptr;
  uint64_t manifestBytes = 0;
  if (verified_root_policy_count != 3) {
    gRootDiagnostic.stage = "policy count invalid";
    return false;
  }
  for (uint64_t index = 0; index < verified_root_policy_count; ++index) {
    const NativeVerifiedBlockPolicy &policy = verified_root_policies[index];
    if (!policy.manifest || policy.manifestBytes < VR_HEADER_BYTES + VR_SIGNATURE_BYTES) {
      gRootDiagnostic.stage = "policy envelope invalid";
      return false;
    }
    uint64_t imageBytes = 0;
    for (unsigned i = 0; i < 8; ++i) {
      imageBytes |= static_cast<uint64_t> (policy.manifest[24 + i]) << (8 * i);
    }
    if (imageBytes != bytes) {
      continue;
    }
    if (manifest) {
      gRootDiagnostic.stage = "duplicate capacity-matching policy";
      return false;
    }
    manifest = policy.manifest;
    manifestBytes = policy.manifestBytes;
  }
  if (!manifest) {
    gRootDiagnostic.stage = "no capacity-matching policy";
    return false;
  }
  // A header-only policy carries its hash table in the root image instead of the boot image.
  const bool headerOnly = manifestBytes == VR_HEADER_BYTES + VR_SIGNATURE_BYTES;
  uint64_t hashBytes = 0;
  if (headerOnly) {
    uint64_t count = 0;
    for (unsigned i = 0; i < 8; ++i) count |= static_cast<uint64_t> (manifest[32 + i]) << (8 * i);
    if (!count || count > (UINT64_MAX - manifestBytes) / 32) {
      gRootDiagnostic.stage = "policy header block count";
      return false;
    }
    hashBytes = count * 32;
    if (vrootCacheWanted ()) return configureCachedTable (manifest, hashBytes);
    manifestBytes += hashBytes;
  }
  gRootDiagnostic.stage = "policy storage";
  vm_size_t tableBytes = round_page (static_cast<vm_size_t> (manifestBytes));
  if (tableBytes < manifestBytes || tableBytes > UINT64_MAX - PAGE_SIZE) {
    gRootDiagnostic.stage = "policy size overflow";
    return false;
  }
  verifiedStorageBytes = tableBytes + PAGE_SIZE;
  gRootDiagnostic.stage = "policy allocation";
  if (kmem_alloc (kernel_map, &verifiedStorage, verifiedStorageBytes,
                  static_cast<kma_flags_t> (KMA_KOBJECT | KMA_DATA), VM_KERN_MEMORY_SECURITY) != KERN_SUCCESS) {
    verifiedStorage = 0;
    return false;
  }
  __atomic_fetch_add (&native_ufs_vroot_wired_bytes, verifiedStorageBytes, __ATOMIC_RELAXED);
  if (headerOnly) {
    memcpy (reinterpret_cast<void *> (verifiedStorage), manifest, VR_HEADER_BYTES + VR_SIGNATURE_BYTES);
    gRootDiagnostic.stage = "policy table object read";
    if (!readPolicyTable (label, reinterpret_cast<uint8_t *> (verifiedStorage) + VR_HEADER_BYTES + VR_SIGNATURE_BYTES,
                          hashBytes)) {
      return false;
    }
  } else {
    memcpy (reinterpret_cast<void *> (verifiedStorage), manifest, manifestBytes);
  }
  uint8_t *key = reinterpret_cast<uint8_t *> (verifiedStorage + tableBytes);
  memcpy (key, verified_root_key, VR_KEY_BYTES);
  gRootDiagnostic.stage = "policy read-only protection";
  if (mach_vm_protect (kernel_map, verifiedStorage, verifiedStorageBytes,
                       TRUE, VM_PROT_READ) != KERN_SUCCESS) {
    return false;
  }
  gRootDiagnostic.stage = "owner signature and hash table";
  int status = vr_open (reinterpret_cast<const uint8_t *> (verifiedStorage), manifestBytes, key, 1,
                        &vr_xnu_crypto, &verified);
  gRootDiagnostic.verify = static_cast<uint32_t> (status);
  verifiedReady = status == VR_OK && verified.hashes && verified.image_bytes == bytes;
  return verifiedReady;
}

bool NativeUfsBlock::cachedEnvelopeDigest (uint8_t out[48])
{
  if (!envelopeDigestReady) {
    // Thread context (the root mount); the buffer is the query's own, not the bring-up scratch.
    uint8_t *buffer = static_cast<uint8_t *> (IOMallocData (kLegacyMax));
    if (!buffer) return false;
    uint8_t whole[32], envelope[48];
    const uint8_t *header = reinterpret_cast<const uint8_t *> (verifiedStorage);
    const bool ok = hashPolicyTable (table.firstLba, table.tableBytes, buffer, nullptr, header, whole, envelope) &&
                    vrootSame (whole, header + 88, 32);
    IOFreeData (buffer, kLegacyMax);
    if (!ok) return false;
    memcpy (envelopeDigest, envelope, sizeof (envelope));
    __atomic_store_n (&envelopeDigestReady, true, __ATOMIC_RELEASE);
  }
  memcpy (out, envelopeDigest, sizeof (envelopeDigest));
  return true;
}

bool NativeUfsBlock::authenticatesVolume (const char *uuid, uint8_t *manifestDigest)
{
  if (!uuid || !online || !verifiedReady) {
    return false;
  }
  static const char hex[] = "0123456789ABCDEF";
  char expected[37];
  unsigned at = 0;
  for (unsigned i = 0; i < 16; ++i) {
    if (i == 4 || i == 6 || i == 8 || i == 10) {
      expected[at++] = '-';
    }
    expected[at++] = hex[verified.volume_uuid[i] >> 4];
    expected[at++] = hex[verified.volume_uuid[i] & 15];
  }
  expected[at] = 0;
  if (strcmp (uuid, expected)) {
    return false;
  }
  if (manifestDigest && !verified.hashes) {
    if (!cachedEnvelopeDigest (manifestDigest)) return false;
  } else if (manifestDigest) {
    // Hash only the authenticated envelope, excluding allocation padding and the key.
    const uint64_t envelope = VR_HEADER_BYTES + VR_SIGNATURE_BYTES + verified.block_count * 32;
    SHA384_CTX context;
    SHA384_Init (&context);
    SHA384_Update (&context, reinterpret_cast<const void *> (verifiedStorage), envelope);
    SHA384_Final (manifestDigest, &context);
  }
  return true;
}

bool NativeUfsBlock::signedVolumeUuid (char out[37]) const
{
  if (!verifiedReady) {
    return false;
  }
  static const char hex[] = "0123456789ABCDEF";
  unsigned at = 0;
  for (unsigned i = 0; i < 16; ++i) {
    if (i == 4 || i == 6 || i == 8 || i == 10) {
      out[at++] = '-';
    }
    out[at++] = hex[verified.volume_uuid[i] >> 4];
    out[at++] = hex[verified.volume_uuid[i] & 15];
  }
  out[at] = 0;
  return true;
}

// Called from the root authorization query in SourceRootBinding: -1 when `provider` is not a
// UFS window, otherwise 1 if its signed volume UUID equals `uuid`, else 0.
extern "C" int native_ufs_block_authenticates (IOService *provider, const char *uuid, uint8_t *digest)
{
  NativeUfsBlock *block = OSDynamicCast (NativeUfsBlock, provider);
  if (!block) {
    return -1;
  }
  return block->authenticatesVolume (uuid, digest) ? 1 : 0;
}

// What a disk of ours tells macOS about itself, before anybody looks: internal, UFS, and that it keeps to priorities.
// Internal: Disk Arbitration otherwise defers the mounts until login and can unmount the App cryptex during boot.
// UFS and not "Virtual Interface": XNU takes a volume on that for a disk image (MNTK_VIRTUALDEV, MNT_REMOVABLE). It then lets only a
// few of its requests run at a time, reads less ahead and refuses it to programs that may not use removable volumes.
// Every Apple SSD has the Priority feature. Without it XNU holds back utility and background disk access itself, 15 and 25 ms after
// each one while anybody else uses the disk (throttle_lowpri_io), also in a service that somebody urgent waits for. Both devices do
// keep to the priority of a request: PongTurn.h.
extern "C" bool pong_storage_identity (IOService *device)
{
  OSDictionary *protocol = OSDictionary::withCapacity (2);
  OSString *location = OSString::withCString (kIOPropertyInternalKey);
  OSString *interconnect = OSString::withCString ("UFS");
  const bool identified = protocol && location && interconnect &&
      protocol->setObject (kIOPropertyPhysicalInterconnectLocationKey, location) &&
      protocol->setObject (kIOPropertyPhysicalInterconnectTypeKey, interconnect) &&
      device->setProperty (kIOPropertyProtocolCharacteristicsKey, protocol);
  OSSafeReleaseNULL (interconnect);
  OSSafeReleaseNULL (location);
  OSSafeReleaseNULL (protocol);
  OSDictionary *features = OSDictionary::withCapacity (1);
  if (features && features->setObject (kIOStorageFeaturePriority, kOSBooleanTrue)) {
    device->setProperty (kIOStorageFeaturesKey, features);
  }
  OSSafeReleaseNULL (features);
  return identified;
}

bool NativeUfsBlock::start (IOService *provider)
{
  if (!bounceFree || !windowLock || !IOBlockStorageDevice::start (provider)) {
    return false;
  }
  if (!pong_storage_identity (this)) return false;
  // The medium is flash. IOMediaBSDClient answers DKIOCISSOLIDSTATE from this dictionary, found from any media above this device;
  // without it XNU treats the disk as rotating (throttle periods, read-ahead and page-in cluster sizes, the mount's MNTK_SSD).
  OSDictionary *characteristics = OSDictionary::withCapacity (1);
  OSString *medium = OSString::withCString (kIOPropertyMediumTypeSolidStateKey);
  if (characteristics && medium && characteristics->setObject (kIOPropertyMediumTypeKey, medium)) {
    setProperty (kIOPropertyDeviceCharacteristicsKey, characteristics);
  }
  OSSafeReleaseNULL (medium);
  OSSafeReleaseNULL (characteristics);
  online = true;
  registerService ();
  return true;
}

IOReturn NativeUfsBlock::doAsyncReadWrite (IOMemoryDescriptor *buffer, UInt64 block, UInt64 count,
                                           IOStorageAttributes *attributes, IOStorageCompletion *completion)
{
  if (!buffer || !completion || !completion->action || !count || block >= bytes / 512 ||
      count > bytes / 512 - block || buffer->getLength () < count * 512) {
    return kIOReturnBadArgument;
  }
  if (buffer->getDirection () != kIODirectionIn) {
    return kIOReturnNotWritable;
  }
  if (!online) {
    return kIOReturnNotReady;
  }
  struct Operations {
    const char *window;
    IOMemoryDescriptor *buffer;
    const vr_view *view;
    const VrootTable *table;   // cached table mode when view->hashes is null
    unsigned urgency;
    void lock () {}     // the request's own bounce buffer holds its snapshot
    void unlock () {}
    IOReturn read (uint64_t lba, uint32_t blocks, void *out) {
      uint64_t t0 = timerTicks ();
      IOReturn r = windowRead (lba, blocks, out, urgency);
      __atomic_fetch_add (&native_ufs_read_ticks, timerTicks () - t0, __ATOMIC_RELAXED);
      return r;
    }
    IOReturn verify (uint64_t index, uint8_t *data, size_t length) {
      uint64_t t0 = timerTicks ();
      int status;
      if (view->hashes) {
        status = vr_verify_block (view, index, data, length, &vr_xnu_crypto);
      } else {
        VrootKernelOps ops;
        status = vrootVerifyBlock (gVrootCache, ops, *table, *view, index, data, length, &vr_xnu_crypto);
      }
      __atomic_fetch_add (&native_ufs_verify_ticks, timerTicks () - t0, __ATOMIC_RELAXED);
      if (status != VR_OK) {
        gRootDiagnostic.stage = "read block integrity";
        gRootDiagnostic.verify = static_cast<uint32_t> (status);
        __atomic_fetch_add (&native_ufs_integrity_failures, 1, __ATOMIC_RELAXED);
        return kIOReturnNotPrivileged;
      }
      __atomic_fetch_add (&native_ufs_verified_blocks, 1, __ATOMIC_RELAXED);
      volume_name::apply (window, index, data, length, [] (const uint8_t *block, uint8_t *digest) {
        return vr_xnu_crypto.sha256 (block, volume_name::kBlockBytes, digest) != 0; });
      boot_progress_poll ();
      return kIOReturnSuccess;
    }
    uint64_t copy (uint64_t offset, const void *data, uint64_t length) {
      const uint64_t t=mach_absolute_time();
      uint64_t copied = buffer->writeBytes (offset, data, length);
      __atomic_fetch_add(&finalCopyTicks,mach_absolute_time()-t,__ATOMIC_RELAXED);
      if (copied == length) __atomic_fetch_add (&native_ufs_block_reads, 1, __ATOMIC_RELAXED);
      return copied;
    }
  } operations = { label, buffer, &verified, &table, PongTurn::of (attributes ? attributes->priority : 0) };
  const uint64_t entered = mach_absolute_time ();
  uint8_t *bounce = takeBounce (operations.urgency);
  UfsWindowResult outcome = ufsReadWindow (operations, absolute, bytes, block, count, bounce);
  giveBounce (bounce);
  __atomic_fetch_add (&gWindowRequests, 1, __ATOMIC_RELAXED);
  __atomic_fetch_add (&gWindowBytes, outcome.done, __ATOMIC_RELAXED);
  __atomic_fetch_add (&gWindowTicks, mach_absolute_time () - entered, __ATOMIC_RELAXED);
  IOReturn result = outcome.status;
  uint64_t done = outcome.done;
  if (result != kIOReturnSuccess) {
    __atomic_fetch_add (&native_ufs_block_failures, 1, __ATOMIC_RELAXED);
    gRootDiagnostic.result = static_cast<uint32_t> (result);
    rootDiagnosticFailure ("root window read failed");
  }
  completion->action (completion->target, completion->parameter, result, done);
  return kIOReturnSuccess;
}
void NativeUfsBlock::free ()
{
  if (table.where) {
    VrootKernelOps ops;
    vrootTableDrop (gVrootCache, ops, table);
    table = {};
  }
  if (tableHashStorage) {
    kmem_free (kernel_map, tableHashStorage, tableHashBytes);
    __atomic_fetch_sub (&native_ufs_vroot_wired_bytes, tableHashBytes, __ATOMIC_RELAXED);
    tableHashStorage = 0;
  }
  if (tableIndexStorage) {
    kmem_free (kernel_map, tableIndexStorage, tableIndexBytes);
    __atomic_fetch_sub (&native_ufs_vroot_wired_bytes, tableIndexBytes, __ATOMIC_RELAXED);
    tableIndexStorage = 0;
  }
  if (verifiedStorage) {
    kmem_free (kernel_map, verifiedStorage, verifiedStorageBytes);
    __atomic_fetch_sub (&native_ufs_vroot_wired_bytes, verifiedStorageBytes, __ATOMIC_RELAXED);
    verifiedStorage = 0;
  }
  verifiedReady = false;
  for (unsigned k = 0; k < kBounces; ++k) {
    if (bounces[k]) IOFree (bounces[k], kDataMax);
    bounces[k] = nullptr;
  }
  bounceFree = 0;
  if (windowLock) {
    IOLockFree (windowLock);
    windowLock = nullptr;
  }
  IOBlockStorageDevice::free ();
}

// Ordered publication of the root windows. The original owner-trust code resolves the SystemOS
// volume by UUID immediately after the root is mounted, so SystemOS must already have published its
// volume media by then; the OS window (whose volume is the root being waited for) goes last.
static NativeUfsBlock *gPendingDevice[4];
static unsigned gPending;
static bool gPendingAttached[4];
static char gPendingUuid[4][37];
static UfsRootPlan gPublicationPlan;
static NativeUfs *gPendingProvider;

static bool mediaWithUuidExists (const char *uuid, NativeUfsBlock *window)
{
  OSDictionary *matching = IOService::serviceMatching ("IOMedia");
  OSDictionary *properties = OSDictionary::withCapacity (1);
  OSString *wanted = OSString::withCString (uuid);
  bool found = false;
  if (matching && properties && wanted && properties->setObject ("UUID", wanted) &&
      matching->setObject ("IOPropertyMatch", properties)) {
    OSIterator *iterator = IOService::getMatchingServices (matching);
    if (iterator) {
      for (unsigned matches = 0; matches < 64 && !found; ++matches) {
        IORegistryEntry *media = OSDynamicCast (IORegistryEntry, iterator->getNextObject ());
        if (!media) break;
        IORegistryIterator *parents = IORegistryIterator::iterateOver (
          media, gIOServicePlane, kIORegistryIterateRecursively | kIORegistryIterateParents);
        if (parents) {
          found = ufsMediaHasAncestor (*parents, window);
          parents->release ();
        }
      }
      iterator->release ();
    }
  }
  OSSafeReleaseNULL (wanted);
  OSSafeReleaseNULL (properties);
  OSSafeReleaseNULL (matching);
  return found;
}

// What sits below the window in the service plane, matched or not (getMatchingServices lists only services whose matching has
// finished, so media held up in matching would not show): each entry's class, BSD name, busy count and whether its matching is done.
static void captureMissingMedia (const char *uuid, IOService *window)
{
  int used = snprintf (gRootMediaText, sizeof (gRootMediaText), "Waiting for signed UUID %s\n", uuid);
  IORegistryIterator *children = window ? IORegistryIterator::iterateOver (window, gIOServicePlane, kIORegistryIterateRecursively) : nullptr;
  unsigned count = 0;
  while (children && used < int (sizeof (gRootMediaText)) - 160 && count++ < 8) {
    IOService *entry = OSDynamicCast (IOService, children->getNextObject ());
    if (!entry) break;
    OSString *id = OSDynamicCast (OSString, entry->getProperty ("UUID"));
    OSString *bsd = OSDynamicCast (OSString, entry->getProperty (kIOBSDNameKey));
    used += snprintf (gRootMediaText + used, sizeof (gRootMediaText) - used, "%.32s %.12s busy=%u matched=%u uuid=%.36s\n",
                      entry->getMetaClass ()->getClassName (), bsd ? bsd->getCStringNoCopy () : "-", entry->getBusyState (),
                      entry->isInactive () ? 2u : (entry->getState () & kIOServiceMatchedState) ? 1u : 0u,
                      id ? id->getCStringNoCopy () : "-");
  }
  OSSafeReleaseNULL (children);
}

// Used only for objects that were never started/published. Started objects
// retain their owner references even on a later failure; clients can have I/O.
static void discardPendingWindow (unsigned index)
{
  NativeUfsBlock *device = gPendingDevice[index];
  if (!device) return;
  if (gPendingAttached[index]) device->detach (gPendingProvider);
  gPendingAttached[index] = false;
  gPendingDevice[index] = nullptr;
  device->release ();
}

static void publishThread (void *, wait_result_t)
{
  struct Operations {
    bool start (unsigned index) {
      NativeUfsBlock *device = gPendingDevice[index];
      gRootDiagnostic.stage = "root window service start";
      gRootDiagnostic.publicationPhase = static_cast<unsigned> (UfsRootPhase::Start);
      gRootDiagnostic.publicationWindow = index;
      if (!device->start (gPendingProvider)) return false;
      native_ufs_blocks_published = native_ufs_blocks_published + 1;
      IOLog ("NativeUfs: published %s\n", device->windowLabel ());
      return true;
    }
    bool wait (unsigned index) {
      NativeUfsBlock *device = gPendingDevice[index];
      const char *uuid = gPendingUuid[index];
      gRootDiagnostic.stage = "media publication";
      gRootDiagnostic.publicationPhase = static_cast<unsigned> (UfsRootPhase::Media);
      gRootDiagnostic.publicationWindow = index;
      bool ready = false;
      // Diagnostic mode affects reporting only, never the dependency gate.
      for (unsigned tick = 0; tick <= 300; ++tick) {
        ready = mediaWithUuidExists (uuid, device);
        if (ready || tick == 300) break;
        if (tick && tick % 50 == 0) {
          // Every 5 s: what the IOKit side has published so far, and whether the window's own matching is still busy.
          captureMissingMedia (uuid, device);
          IOLog ("NativeUfs: %s volume %s still missing after %u s, window busy %u\n%s", device->windowLabel (), uuid,
                 tick / 10, device->getBusyState (), gRootMediaText);
        }
        IOSleep (100);
      }
      IOLog ("NativeUfs: %s volume %s %s\n", device->windowLabel (), uuid, ready ? "ready" : "not ready");
      if (!ready) {
        captureMissingMedia (uuid, device);
        IOLog ("NativeUfs: media at timeout, window busy %u\n%s", device->getBusyState (), gRootMediaText);
      }
      return ready;
    }
    void discard (unsigned index) { discardPendingWindow (index); }
  } operations;
  UfsRootPublicationResult result = ufsPublishRootWindows (operations, gPublicationPlan);
  if (result.phase != UfsRootPhase::Complete) {
    gRootDiagnostic.result = result.phase == UfsRootPhase::Start ? kIOReturnIOError : kIOReturnTimeout;
    const char *reason = result.phase == UfsRootPhase::Start ? "root window service start failed" :
      (!strcmp (gPendingDevice[result.index]->windowLabel (), "SystemOS") ?
       "SystemOS signed volume not found" : "signed root window volume not found");
    IOLog ("NativeUfs: root publisher stopped at window %u; published=%u\n", result.index, result.published);
    // Start failures have already released their unpublished object; do not
    // dereference it here. The media-failure object is deliberately retained.
    rootDiagnosticFailure (reason);
  }
  gPendingProvider->release ();  // Balanced with successful thread dispatch.
}
bool NativeUfs::startRoot (IOService *provider)
{
  const char *why = "";
  native_ufs_root_step = 1;
  if (!hostBringUp (5)) {
    rootDiagnosticFailure ("pong host bring-up");
    IOLog ("NativeUfs: root bring-up failed: %s\n", gRootDiagnostic.stage);
    return false;
  }
  native_ufs_root_step = 2;
  RootLayout *layout = static_cast<RootLayout *> (IOMalloc (sizeof (RootLayout)));
  if (!layout || !findRootLayout (layout, &why)) {
    rootDiagnosticFailure (layout ? why : "root layout allocation failed");
    IOLog ("NativeUfs: root layout failed: %s\n", gRootDiagnostic.stage);
    if (layout) IOFree (layout, sizeof (RootLayout));
    return false;
  }
  native_ufs_root_step = 3;
  if (layout->manifestStatus != 0) {
    rootDiagnosticFailure ("root manifest rejected");
    IOLog ("NativeUfs: no valid root manifest in pmos (status %u, magic %08x %08x)\n",
           layout->manifestStatus, layout->magic0, layout->magic1);
    IOFree (layout, sizeof (RootLayout));
    return false;
  }
  gRootObjects = layout->objects;
  for (unsigned i = 0; i < layout->objects; ++i) gRootObject[i] = layout->object[i];
  gRootObjectBase = layout->userdataFirst * 4096ULL;
  const char *names[4] = {};
  for (unsigned i = 0; i < layout->windows; ++i) names[i] = layout->window[i].name;
  if (!ufsBuildRootPlan (names, layout->windows, gPublicationPlan)) {
    rootDiagnosticFailure ("root windows require distinct OS and SystemOS");
    IOFree (layout, sizeof (RootLayout));
    return false;
  }
  if (!IOService::start (provider)) {
    rootDiagnosticFailure ("root IOService start failed");
    IOFree (layout, sizeof (RootLayout));
    return false;
  }
  // Prepare all windows or publish none. Diagnostics never decide policy.
  gPending = 0;
  gPendingProvider = this;
  struct Operations {
    NativeUfs *owner;
    RootLayout *layout;
    bool prepare (unsigned index) {
      gRootDiagnostic.stage = "root window allocation/configuration";
      gRootDiagnostic.publicationPhase = static_cast<unsigned> (UfsRootPhase::Prepare);
      gRootDiagnostic.publicationWindow = index;
      gRootDiagnostic.windowBytes = layout->window[index].size;
      NativeUfsBlock *device = OSTypeAlloc (NativeUfsBlock);
      gPendingDevice[index] = device;
      gPendingAttached[index] = false;
      gPendingUuid[index][0] = 0;
      uint64_t absolute = layout->userdataFirst * 4096ULL + layout->window[index].offset;
      if (!device || !device->init (static_cast<OSDictionary *> (nullptr)) ||
          !device->configure (layout->window[index].name, absolute, layout->window[index].size)) return false;
      gRootDiagnostic.stage = "root window attachment";
      if (!device->attach (owner)) return false;
      gPendingAttached[index] = true;
      ++gPending;
      gRootDiagnostic.prepared = gPending;
      return true;
    }
    bool validate () {
      gRootDiagnostic.stage = "signed window identities";
      gRootDiagnostic.publicationPhase = static_cast<unsigned> (UfsRootPhase::Identity);
      for (unsigned i = 0; i < gPending; ++i) {
        gRootDiagnostic.publicationWindow = i;
        static const char *const expected[] = {
          "84581E99-85BE-4957-AC53-2947E887B3E4",
          "6678E466-2F88-4C56-9408-DC7361BAA0BA",
          "F2AEA010-C8EB-4AF8-92A9-4B90781CD668"
        };
        if (i>=3 || !gPendingDevice[i]->signedVolumeUuid (gPendingUuid[i]) ||
            strcmp(expected[i],gPendingUuid[i])) return false;
        IOLog("PONG signed %s %s\n",gPendingDevice[i]->windowLabel(),gPendingUuid[i]);
        for (unsigned j = 0; j < i; ++j) if (!strcmp (gPendingUuid[i], gPendingUuid[j])) return false;
      }
      return true;
    }
    bool schedule () {
      gRootDiagnostic.stage = "root publisher thread";
      gRootDiagnostic.publicationPhase = static_cast<unsigned> (UfsRootPhase::Schedule);
      gRootDiagnostic.publicationWindow = 0xffffffff;
      thread_t thread = nullptr;
      owner->retain ();
      if (kernel_thread_start (publishThread, nullptr, &thread) != KERN_SUCCESS) {
        owner->release ();
        return false;
      }
      thread_deallocate (thread);
      return true;
    }
    void discard (unsigned index) { discardPendingWindow (index); }
  } operations = { this, layout };
  UfsRootPublicationResult result = ufsPrepareRootWindows (operations, layout->windows);
  IOFree (layout, sizeof (RootLayout));
  if (result.phase != UfsRootPhase::Complete) {
    gPending = 0;
    gRootDiagnostic.result = result.phase == UfsRootPhase::Identity ? kIOReturnNotPrivileged :
      result.phase == UfsRootPhase::Schedule ? kIOReturnNoResources : kIOReturnError;
    IOLog ("NativeUfs: root preparation failed phase=%u window=%u; nothing published\n",
           static_cast<unsigned> (result.phase), result.index);
    IOService::stop (provider);
    rootDiagnosticFailure (result.phase == UfsRootPhase::Schedule ? "root publisher thread creation failed" :
                          result.phase == UfsRootPhase::Identity ? "signed window identities rejected" :
                          "root window preparation failed");
    return false;
  }
  return true;
}
