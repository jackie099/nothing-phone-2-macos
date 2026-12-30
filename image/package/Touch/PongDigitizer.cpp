// SPDX-License-Identifier: BSD-2-Clause-Patent
// IOHIDDevice path after UniXNU-sheng c47c499, package/HidInputProbe.cpp.
// Touch-screen descriptor adapted from ShengHidInput/NativeHidInput.cpp.
// See LICENSE.sheng-hid and scripts/LICENSE.sheng.
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOCatalogue.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <libkern/c++/OSIterator.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/OSKextLib.h>
#include <libkern/libkern.h>
#include <mach/kmod.h>
#include <sys/errno.h>
#include "Keyboard.h"
extern "C" bool pong_inject_enabled(void);

static_assert(sizeof(IOHIDDevice) == 0xd0, "26C5035r IOHIDDevice");
extern kmod_info_t g_kernel_kmod_info;
extern "C" void pong_hid_static_init(void) __asm__("__GLOBAL__sub_I_PongDigitizer.cpp");
extern "C" bool pong_hid_start(void);
extern "C" bool pong_hid_ready(void);
extern "C" int pong_hid_submit(const uint8_t *, unsigned);

extern "C" void pong_touch_corner_fixture(uint8_t (&report)[62]);

// Logical X = 0..1079, Y = 0..2411, matching the portrait scanout.
// Report 3: tip, confidence, six pad bits, contact ID, two LE16 coordinates.
// Ten parallel fingers, contact count includes the explicit tip-up entries.
#define CONTACT \
  0x09,0x22,0xa1,0x02, 0x09,0x42,0x15,0x00,0x25,0x01,0x75,0x01,0x95,0x01,0x81,0x02, \
  0x09,0x47,0x81,0x02, 0x75,0x06,0x81,0x03, 0x09,0x51,0x75,0x08,0x26,0xff,0x00,0x81,0x02, \
  0x05,0x01,0x09,0x30,0x26,0x37,0x04,0x75,0x10,0x81,0x02,0x09,0x31,0x26,0x6b,0x09,0x81,0x02,0x05,0x0d,0xc0,
static const uint8_t digitizerDescriptor[] = {
  0x05,0x0d,0x09,0x04,0xa1,0x01,0x85,0x03,
  CONTACT CONTACT CONTACT CONTACT CONTACT
  CONTACT CONTACT CONTACT CONTACT CONTACT
  0x09,0x54,0x75,0x08,0x95,0x01,0x15,0x00,0x25,0x0a,0x81,0x02,0xc0
};
#undef CONTACT

// The 26C5035r collection's AppleMultitouch touchscreen match is for
// Apple hardware. Its prelinked generic IOHIDEventDriver personality is
// limited to game controllers. Give the existing IOHIDFamily driver one
// match for our own IOHIDInterface. No rematch of existing devices.
static bool matchPongInterface(OSString *uuid) {
  OSDictionary *driver = IOService::serviceMatching("IOHIDInterface");
  OSDictionary *parent = uuid ? IOService::serviceMatching("PongDigitizer")
                              : IOService::serviceMatching("PongKeyboard");
  OSArray *list = OSArray::withCapacity(1);
  OSString *family = OSString::withCString("com.apple.iokit.IOHIDFamily");
  OSString *name = OSString::withCString("IOHIDEventDriver");
  OSNumber *page = OSNumber::withNumber(uuid ? 13ULL : 1ULL, 32);
  OSNumber *usage = OSNumber::withNumber(uuid ? 4ULL : 6ULL, 32);
  OSNumber *score = OSNumber::withNumber(50000ULL, 32);
  bool ok = score && driver && parent && list && family && name && page && usage && gIOCatalogue &&
            driver->setObject("IOParentMatch", parent) &&
            driver->setObject("CFBundleIdentifier", family) &&
            driver->setObject("IOPersonalityPublisher", family) &&
            driver->setObject("IOProbeScore", score) &&
            driver->setObject("IOClass", name) &&
            driver->setObject("PrimaryUsagePage", page) &&
            driver->setObject("PrimaryUsage", usage) &&
            driver->setObject("Built-In", kOSBooleanTrue) &&
            (!uuid || (driver->setObject("DisplayIntegrated", kOSBooleanTrue) &&
            driver->setObject("DigitizerCollectionDispatch", kOSBooleanTrue) &&
            driver->setObject("displayUUID", uuid) && driver->setObject("kUSBContainerID", uuid))) &&
            list->setObject(driver) && gIOCatalogue->addDrivers(list, false);
  OSSafeReleaseNULL(score);
  OSSafeReleaseNULL(usage);
  OSSafeReleaseNULL(page);
  OSSafeReleaseNULL(name);
  OSSafeReleaseNULL(family);
  OSSafeReleaseNULL(list);
  OSSafeReleaseNULL(parent);
  OSSafeReleaseNULL(driver);
  return ok;
}

class PongDigitizer : public IOHIDDevice {
  OSDeclareDefaultStructors(PongDigitizer)
  IOWorkLoop *loop = nullptr;
public:
  IOWorkLoop *getWorkLoop() const override { return loop; }
  OSString *newTransportString() const override { return OSString::withCString("SPI"); }
  OSString *newProductString() const override { return OSString::withCString("Pong GT9916 Touch Screen"); }
  IOReturn newReportDescriptor(IOMemoryDescriptor **out) const override {
    if (!out) return kIOReturnBadArgument;
    *out = IOBufferMemoryDescriptor::withBytes(digitizerDescriptor, sizeof digitizerDescriptor, kIODirectionNone);
    return *out ? kIOReturnSuccess : kIOReturnNoMemory;
  }
  bool start(IOService *provider) override {
    loop = IOWorkLoop::workLoop();
    if (!loop || !setProperty("HIDDefaultBehavior", true) || !setProperty("Built-In", true) ||
        !setProperty("DisplayIntegrated", true) || !setProperty("DigitizerCollectionDispatch", true) ||
        !setProperty("PrimaryUsagePage", 0x0dULL, 32) || !setProperty("PrimaryUsage", 4ULL, 32))
      return false;
    // WindowServer looks up the touchscreen by the framebuffer's UUID.
    // Install both properties before IOHIDDevice publishes its interface.
    OSDictionary *match = serviceMatching("NativeLegacyDisplay");
    IOService *display = match ? waitForMatchingService(match, 5000000000ULL) : nullptr;
    OSSafeReleaseNULL(match);
    OSObject *value = display ? display->copyProperty("IOMFBUUID") : nullptr;
    OSString *uuid = OSDynamicCast(OSString, value);
    bool paired = uuid && uuid->getLength() == 36 &&
                  setProperty("displayUUID", uuid) && setProperty("kUSBContainerID", uuid);
    bool matched = paired && matchPongInterface(uuid);
    OSSafeReleaseNULL(value);
    OSSafeReleaseNULL(display);
    IOLog("pong-touch: HID displayUUID=%u scopedMatch=%u\n", unsigned(paired), unsigned(matched));
    if (!matched) return false;
    // Static diagnostic only, never dispatched to the input system.
    // Display UUID + native axes let WS apply its own orientation exactly once.
    uint8_t corners[62] = {};
    pong_touch_corner_fixture(corners);
    setProperty("PongPanelCornerReport", corners, sizeof(corners));
    return IOHIDDevice::start(provider);
  }
  void free() override {
    OSSafeReleaseNULL(loop);
    IOHIDDevice::free();
  }
};
OSDefineMetaClassAndStructors(PongDigitizer, IOHIDDevice)

class PongKeyboard final : public IOHIDDevice {
  OSDeclareDefaultStructors(PongKeyboard)
  IOWorkLoop *loop=nullptr;
public:
  IOWorkLoop *getWorkLoop() const override { return loop; }
  OSString *newTransportString() const override { return OSString::withCString("SPI"); }
  OSString *newProductString() const override { return OSString::withCString("Pong Development Keyboard"); }
  IOReturn newReportDescriptor(IOMemoryDescriptor **out) const override {
    if (!out) return kIOReturnBadArgument;
    *out=IOBufferMemoryDescriptor::withBytes(PongKeys::descriptor,sizeof PongKeys::descriptor,kIODirectionNone);
    return *out ? kIOReturnSuccess : kIOReturnNoMemory;
  }
  bool start(IOService *provider) override {
    loop=IOWorkLoop::workLoop();
    return loop && setProperty("HIDDefaultBehavior",true) && setProperty("Built-In",true) &&
           setProperty("PrimaryUsagePage",1ULL,32) && setProperty("PrimaryUsage",6ULL,32) &&
           matchPongInterface(nullptr) && IOHIDDevice::start(provider);
  }
  void free() override { OSSafeReleaseNULL(loop); IOHIDDevice::free(); }
};
OSDefineMetaClassAndStructors(PongKeyboard, IOHIDDevice)
static PongKeyboard *keyboard;
static PongDigitizer *device;
static bool hasService(IORegistryEntry *parent, unsigned depth, bool keys=false) {
  if (!depth) return false;
  OSIterator *children = parent->getChildIterator(gIOServicePlane);
  if (!children) return false;
  bool found = false;
  while (OSObject *child = children->getNextObject()) {
    IOService *service = OSDynamicCast(IOService, child);
    if (!service) continue;
    if (service->metaCast("IOHIDEventService") && (service->getState() & kIOServiceRegisteredState)) {
      OSObject *p = service->copyProperty("PrimaryUsagePage"), *u = service->copyProperty("PrimaryUsage");
      OSNumber *page = OSDynamicCast(OSNumber, p), *usage = OSDynamicCast(OSNumber, u);
      found = page && usage && page->unsigned32BitValue() == (keys?1u:13u) &&
              usage->unsigned32BitValue() == (keys?6u:4u);
      if (found && !keys) {
        OSObject *id = service->copyProperty("displayUUID");
        OSObject *expected = device->copyProperty("displayUUID");
        found = id && expected && expected->isEqualTo(id);
        static bool warned;
        if (found || !warned) {
          IOLog("pong-touch: HID event service=%s usage=0d/04 serviceUUID=%u\n",
                service->getMetaClass()->getClassName(), unsigned(found));
          warned = true;
        }
        OSSafeReleaseNULL(expected);
        OSSafeReleaseNULL(id);
      }
      OSSafeReleaseNULL(p);
      OSSafeReleaseNULL(u);
    }
    if (found || hasService(service, depth - 1, keys)) { found = true; break; }
  }
  children->release();
  return found;
}
extern "C" bool pong_hid_ready() { return device && hasService(device, 4); }

bool PongKeys::ready() {
  auto *k=__atomic_load_n(&keyboard,__ATOMIC_ACQUIRE);
  return k && !k->isInactive() && hasService(k,4,true);
}
bool PongKeys::send(const uint8_t (&bytes)[8]) {
  auto *r=IOBufferMemoryDescriptor::withBytes(bytes,sizeof bytes,kIODirectionNone);
  if (!r) return false;
  IOReturn rc=keyboard->handleReport(r,kIOHIDReportTypeInput,0);
  r->release();
  return rc==kIOReturnSuccess;
}

extern "C" bool pong_hid_start() {
  // Single touch worker, single attempt. The successful service and
  // reference live until the next boot.
  OSReturn rc = OSKextLoadKextWithIdentifier("com.apple.iokit.IOHIDFamily");
  const OSSymbol *name = OSSymbol::withCStringNoCopy("IOHIDDevice");
  const OSMetaClass *meta = name ? OSMetaClass::copyMetaClassWithName(name) : nullptr;
  OSSafeReleaseNULL(name);
  bool bound = meta && meta == &IOHIDDevice::gMetaClass &&
               meta->getClassSize() == sizeof(IOHIDDevice) && meta->getSuperClass() == IOService::metaClass;
  IOLog("pong-touch: HID family=%x bound=%u\n", unsigned(rc), unsigned(bound));
  if (meta) meta->releaseMetaClass();
  if (!bound || (rc != kOSReturnSuccess && rc != kOSKextReturnStartStopError)) return false;
  OSDictionary *match = IOService::serviceMatching("IOHIDResource");
  IOService *resource = match ? IOService::waitForMatchingService(match, 5000000000ULL) : nullptr;
  OSSafeReleaseNULL(match);
  if (!resource) { IOLog("pong-touch: no IOHIDResource\n"); return false; }
  void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
  if (handle) pong_hid_static_init();
  if (!handle || OSMetaClass::postModLoad(handle) != kOSReturnSuccess) {
    resource->release();
    return false;
  }
  // Both classes share the one deferred metaclass initializer. Never
  // publish a keyboard or match its interface on a normal boot.
  if (pong_inject_enabled()) {
    auto *k=new PongKeyboard;
    bool linked=k && k->init() && k->attach(resource);
    if (linked && k->start(resource)) __atomic_store_n(&keyboard,k,__ATOMIC_RELEASE);
    else {
      if (linked) k->detach(resource);
      OSSafeReleaseNULL(k);
    }
    IOLog("pong-inject: keyboard started=%u\n",unsigned(keyboard!=nullptr));
  }
  PongDigitizer *d = new PongDigitizer;
  bool attached = d && d->init() && d->attach(resource);
  bool started = attached && d->start(resource);
  if (started) device = d;
  else {
    if (attached) d->detach(resource);
    OSSafeReleaseNULL(d);
  }
  resource->release();
  IOLog("pong-touch: HID attached=%u started=%u\n", unsigned(attached), unsigned(started));
  return started;
}

// kern.pong_touch_lifted: 0 while a finger is on the screen, else the milliseconds since the last one left (at most a day; a day before the first).
static uint64_t liftedAt;   // absolute time, 1 while touched
extern "C" int pong_touch_lifted(void) {
  const uint64_t at = __atomic_load_n(&liftedAt, __ATOMIC_ACQUIRE);
  uint64_t ns = 0;
  if (at == 1) return 0;
  absolutetime_to_nanoseconds(mach_absolute_time() - at, &ns);
  return !at || ns >= 86400000000000ull ? 86400000 : ns < 1000000 ? 1 : int(ns / 1000000);
}
extern "C" int pong_hid_submit(const uint8_t *data, unsigned size) {
  if (!device || !data || size != 62 || data[0] != 3 || data[61] > 10) return kIOReturnBadArgument;
  bool tip = false;
  for (unsigned i = 0; i < 10; ++i) tip |= data[1 + 6 * i] & 1;
  if (tip) __atomic_store_n(&liftedAt, 1, __ATOMIC_RELEASE);
  else if (__atomic_load_n(&liftedAt, __ATOMIC_RELAXED) == 1) __atomic_store_n(&liftedAt, mach_absolute_time(), __ATOMIC_RELEASE);
  IOBufferMemoryDescriptor *report = IOBufferMemoryDescriptor::withBytes(data, size, kIODirectionNone);
  if (!report) return kIOReturnNoMemory;
  IOReturn rc = device->handleReport(report, kIOHIDReportTypeInput, 0);
  report->release();
  return rc;
}
