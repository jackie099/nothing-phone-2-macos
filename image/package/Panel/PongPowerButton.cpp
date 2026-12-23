// SPDX-License-Identifier: BSD-2-Clause-Patent
// Independent device and scoped event driver match following PongDigitizer.
// See Touch/LICENSE.sheng-hid and scripts/LICENSE.sheng.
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

static_assert(sizeof(IOHIDDevice) == 0xd0, "26C5035r IOHIDDevice");
extern kmod_info_t g_kernel_kmod_info;
extern "C" void pong_button_static_init(void) __asm__("__GLOBAL__sub_I_PongPowerButton.cpp");

static IOService *buttonResource() {
  OSReturn rc = OSKextLoadKextWithIdentifier("com.apple.iokit.IOHIDFamily");
  const OSSymbol *name = OSSymbol::withCStringNoCopy("IOHIDDevice");
  const OSMetaClass *meta = name ? OSMetaClass::copyMetaClassWithName(name) : nullptr;
  OSSafeReleaseNULL(name);
  bool bound = meta && meta == &IOHIDDevice::gMetaClass &&
               meta->getClassSize() == sizeof(IOHIDDevice) && meta->getSuperClass() == IOService::metaClass;
  IOLog("pong-key: HID family=%x bound=%u\n", unsigned(rc), unsigned(bound));
  if (meta) meta->releaseMetaClass();
  if (!bound || (rc != kOSReturnSuccess && rc != kOSKextReturnStartStopError)) return nullptr;
  OSDictionary *match = IOService::serviceMatching("IOHIDResource");
  IOService *resource = match ? IOService::waitForMatchingService(match, 5000000000ULL) : nullptr;
  OSSafeReleaseNULL(match);
  if (!resource) { IOLog("pong-key: no IOHIDResource\n"); return nullptr; }
  void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
  if (handle) pong_button_static_init();
  if (!handle || OSMetaClass::postModLoad(handle) != kOSReturnSuccess) {
    resource->release();
    return nullptr;
  }
  return resource;
}
// One service on purpose. macOS keeps modifier flags per HID service, and
// loginwindow only idles the display for Control+Shift+Power. An unmodified
// Power key sleeps the whole system or opens the shutdown dialog.
static const uint8_t powerDescriptor[] = {
    0x05,0x0c, 0x09,0x01, 0xa1,0x01, // Consumer Control
    0x05,0x07, 0x19,0xe0, 0x29,0xe1, 0x15,0, 0x25,1, 0x75,1, 0x95,2, 0x81,2, // left Control, left Shift
    0x09,0xe5, 0x95,1, 0x81,2, // right Shift (wake only)
    0x05,0x0c, 0x09,0x30, 0x09,0xe9, 0x09,0xea, 0x95,3, 0x81,2, // Power, Volume Increment, Volume Decrement
    0x95,2, 0x81,3, 0xc0
};
static bool matchButton() {
    OSDictionary *d=IOService::serviceMatching("IOHIDInterface");
    OSDictionary *parent=IOService::serviceMatching("PongPowerButton");
    OSArray *list=OSArray::withCapacity(1);
    OSString *family=OSString::withCString("com.apple.iokit.IOHIDFamily");
    OSString *driver=OSString::withCString("IOHIDEventDriver");
    OSNumber *page=OSNumber::withNumber(12ULL,32);
    OSNumber *usage=OSNumber::withNumber(1ULL,32);
    OSNumber *score=OSNumber::withNumber(50000ULL,32);
    bool ok=d && parent && list && family && driver && page && usage && score && gIOCatalogue &&
        d->setObject("IOParentMatch",parent) && d->setObject("CFBundleIdentifier",family) &&
        d->setObject("IOPersonalityPublisher",family) && d->setObject("IOClass",driver) &&
        d->setObject("IOProbeScore",score) && d->setObject("PrimaryUsagePage",page) &&
        d->setObject("PrimaryUsage",usage) && d->setObject("Built-In",kOSBooleanTrue) &&
        list->setObject(d) && gIOCatalogue->addDrivers(list,false);
    OSSafeReleaseNULL(d); OSSafeReleaseNULL(parent); OSSafeReleaseNULL(list);
    OSSafeReleaseNULL(family); OSSafeReleaseNULL(driver);
    OSSafeReleaseNULL(page); OSSafeReleaseNULL(usage); OSSafeReleaseNULL(score);
    return ok;
}
class PongPowerButton final : public IOHIDDevice {
    OSDeclareDefaultStructors(PongPowerButton)
    IOWorkLoop *loop=nullptr;
public:
    IOWorkLoop *getWorkLoop() const override { return loop; }
    OSString *newTransportString() const override { return OSString::withCString("SPMI"); }
    OSString *newProductString() const override { return OSString::withCString("Pong Power Button"); }
    IOReturn newReportDescriptor(IOMemoryDescriptor **out) const override {
        if (!out) return kIOReturnBadArgument;
        *out=IOBufferMemoryDescriptor::withBytes(powerDescriptor,sizeof powerDescriptor,kIODirectionNone);
        return *out?kIOReturnSuccess:kIOReturnNoMemory;
    }
    bool start(IOService *provider) override {
        loop=IOWorkLoop::workLoop();
        return loop && setProperty("HIDDefaultBehavior",true) && setProperty("Built-In",true) &&
               setProperty("PrimaryUsagePage",12ULL,32) && setProperty("PrimaryUsage",1ULL,32) &&
               matchButton() && IOHIDDevice::start(provider);
    }
    void free() override { OSSafeReleaseNULL(loop); IOHIDDevice::free(); }
};
OSDefineMetaClassAndStructors(PongPowerButton, IOHIDDevice)
static PongPowerButton *button;
static bool buttonService(IORegistryEntry *node,unsigned depth) {
    if (!depth) return false;
    OSIterator *it=node->getChildIterator(gIOServicePlane);
    if (!it) return false;
    bool ok=false;
    while (OSObject *o=it->getNextObject()) {
        IOService *s=OSDynamicCast(IOService,o);
        if (s && ((s->metaCast("IOHIDEventService") && (s->getState()&kIOServiceRegisteredState)) ||
                  buttonService(s,depth-1))) { ok=true; break; }
    }
    it->release();
    return ok;
}
extern "C" bool pong_button_start() {
    if (!button) {
        IOService *resource=buttonResource();
        if (!resource) return false;
        auto d=new PongPowerButton;
        bool attached=d && d->init() && d->attach(resource);
        if (attached && d->start(resource)) button=d;
        else {
            if (attached) d->detach(resource);
            OSSafeReleaseNULL(d);
        }
        resource->release();
    }
    if (!button) return false;
    for (unsigned i=0;i<100;++i) {
        if (buttonService(button,4)) {
            IOLog("pong-key: Consumer 0c/30 HID event service ready, modifiers e0 e1 e5\n");
            return true;
        }
        IOSleep(20);
    }
    return false;
}
static bool submitConsumer(uint8_t byte) {
    if (!button) return false;
    auto report=IOBufferMemoryDescriptor::withBytes(&byte,1,kIODirectionNone);
    if (!report) return false;
    IOReturn rc=button->handleReport(report,kIOHIDReportTypeInput,0);
    report->release();
    return rc==kIOReturnSuccess;
}
// Bits follow the descriptor. Refuse Power without both left modifiers.
extern "C" bool pong_button_submit(unsigned keys) {
    if (keys>15 || ((keys&8) && (keys&3)!=3)) return false;
    return submitConsumer(uint8_t(keys));
}
extern "C" bool pong_volume_submit(unsigned bits) {
    return (bits==2||bits==4) && submitConsumer(uint8_t(bits<<3)); // bits 4 and 5
}
