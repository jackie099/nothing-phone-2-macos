// SPDX-License-Identifier: BSD-2-Clause-Patent
// Adapted from UniXNU-sheng c47c499c, package/ShengEthernet.cpp. See LICENSE.sheng.
//
// macOS on pong: en0, a USB-backed IOEthernetController of the original IONetworkingFamily (Apple's IONetworkingFamily-188
// headers, scripts/IONetworkingFamily-188; build-pong-ethernet.py checks the vtable slot for slot against the collection,
// net-ether-26C5035r.json). PongUsb handles CDC-NCM. MTU 1500 via the family default of 1518 with FCS.
//
// 26C5035r can select an already published interface during the initial scan.
// The later Ethernet notification needs a BSD name. The delayed lookup waits
// for platform quiet unless -timesync_bringup selects a 5 s sleep instead.
//
// Boot-args: pong-eth=1 en0 uses CDC-NCM, pong-eth=2 retains the diagnostic forced carrier;
// pong-eth-name=<s>: if the interface has no BSD name <s> seconds after boot (configd's InterfaceNamer names it), the kernel
// asks IONetworkStack for unit 0 itself (setProperties from the kernel task needs no entitlement). 0 or absent: never.
// The monitor thread logs "pong-eth:" lines at fixed uptimes, so the last ones survive the RAM-log wrap.
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOPlatformExpert.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <libkern/OSKextLib.h>
#include <pexpert/pexpert.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <sys/socket.h>
#include <net/kpi_interface.h>
#include <sys/kpi_mbuf.h>
#include <sys/errno.h>
#include "../kits/pong/Usb/PongNet.h"
#include "../kits/pong/Adsp/PongUsbIrq.h"

PongNet::State PongNet::net;

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-anon-enum-enum-conversion"   // the family's headers mix anonymous enums
#define __PRIVATE_SPI__   // the shipped family uses IONetworkController's reserved slots 2-5 (outputStart ... networkInterfaceNotification)
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IONetworkMedium.h>
#pragma clang diagnostic pop

#if !XNU_TARGET_OS_OSX || !__has_feature(ptrauth_calls)
#error PongEthernet requires the macOS arm64e kernel ABI
#endif

static_assert(__is_same(mbuf_t, struct __mbuf *) && __is_same(ifnet_t, struct __ifnet *),
              "expected IOKit opaque networking types");
// The subclass is allocated with the size these headers give; the build passes the collection's.
static_assert(sizeof(IOEthernetController) == PONG_ETHERNET_CONTROLLER_SIZE, "IOEthernetController as the collection has it");

extern kmod_info_t g_kernel_kmod_info;
extern "C" void pong_ethernet_static_init(void) __asm__("__GLOBAL__sub_I_PongEthernet.cpp");
extern "C" void pong_ethernet_probe(void);

namespace {
// A fixed locally administered unicast address (02:50:4f:4e:47:30, "PONG0"): stable across boots, made from no
// device secret. Bit 0 of the first octet clear (unicast), bit 1 set (locally administered).
constexpr uint8_t kAddress[6] = {0x02, 0x50, 0x4f, 0x4e, 0x47, 0x30};
static_assert((kAddress[0] & 0x03) == 0x02, "locally administered unicast");

uint64_t uptimeMs()
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000ULL;
}
}  // namespace

extern "C" int pong_wifi_output(mbuf_t);
extern "C" void pong_wifi_kick(void);
extern "C" unsigned pong_wifi_waits;
extern "C" void pong_wifi_admin(bool);
extern "C" void sheng_wifi_awdl_radio_power(int);
extern "C" unsigned pong_awdl;
static int (*awdlOutput)(mbuf_t);
static void awdlEnabled(bool);
constexpr unsigned kStationRate = 100000000; // nominal Ethernet medium, not PHY telemetry

#include "PongAirPort.h"
class PongEthernet : public IOEthernetController {
    OSDeclareDefaultStructors(PongEthernet)
    IOWorkLoop *loop = nullptr;
    const IONetworkMedium *medium = nullptr;
public:
    IONetworkInterface *netif = nullptr;
    IONetworkStats *stats = nullptr;   // the family counts the bytes, packets are the driver's to count
    bool station = false;
    bool awdl = false;       // AirDrop's second interface on the same radio, a station's in all but name
    uint8_t stationAddress[6] = {};
    bool forced = false;
    volatile uint32_t txPackets = 0;
    volatile uint32_t enables = 0;

    bool start(IOService *provider) override;
    IONetworkInterface *createInterface() override {
        if (!station) return IOEthernetController::createInterface();
        auto iface = OSTypeAlloc(PongAirInterface);
        if (iface) iface->awdl = awdl;
        if (iface && !iface->init(this)) OSSafeReleaseNULL(iface);
        return iface;
    }
    // Wi-Fi pulls what it sends: macOS keeps the rest in fair queues for each connection, those of a priority apart.
    bool pulls() const { return station && !awdl; }
    bool configureInterface(IONetworkInterface *iface) override
    {
        return IOEthernetController::configureInterface(iface) && (!pulls() ||
            iface->configureOutputPullModel(0, 0, 0, IONetworkInterface::kOutputPacketSchedulingModelDriverManaged) == kIOReturnSuccess);
    }
    // Something waits. The dispatcher takes it (pong_wifi_take); this thread has nothing to do until the next packet.
    IOReturn outputStart(IONetworkInterface *, IOOptionBits) override
    {
        if (!__atomic_load_n(&pong_wifi_waits, __ATOMIC_ACQUIRE)) pong_wifi_kick();
        return kIOReturnNoResources;
    }
    // The family's start waits for IOBSD unless the controller says not to (sheng: a boot deadlock under IOResources).
    UInt32 getFeatures() const override { return kIONetworkFeatureNoBSDWait; }
    // Its own work loop, not the provider's (IOResources' is the platform expert's).
    bool createWorkLoop() override
    {
        loop = IOWorkLoop::workLoop();
        return loop != nullptr;
    }
    IOWorkLoop *getWorkLoop() const override { return loop; }
    void free() override
    {
        OSSafeReleaseNULL(loop); // The family releases its own retain in IONetworkController::free.
        IOEthernetController::free();
    }
    IOReturn getHardwareAddress(IOEthernetAddress *out) override
    {
        if (!out) return kIOReturnBadArgument;
        memcpy(out->bytes, station ? stationAddress : kAddress, sizeof kAddress);
        return kIOReturnSuccess;
    }
    IOReturn enable(IONetworkInterface *iface) override
    {
        if (awdl) { awdlEnabled(true); return kIOReturnSuccess; }
        if (station) { pong_wifi_admin(true); return iface->startOutputThread(); }
        PongNet::change(PongNet::kEnabled, PongNet::kEnabled);
        pong_usbnet_ring();
        __atomic_fetch_add(&enables, 1u, __ATOMIC_RELAXED);
        return kIOReturnSuccess;
    }
    IOReturn disable(IONetworkInterface *iface) override
    {
        if (awdl) { awdlEnabled(false); return kIOReturnSuccess; }
        if (station) {
            iface->stopOutputThread();
            iface->flushOutputQueue();
            pong_wifi_admin(false);
            return kIOReturnSuccess;
        }
        PongNet::change(PongNet::kEnabled, 0);
        pong_usbnet_ring();
        return kIOReturnSuccess;
    }
    // No IOOutputQueue: the return is an errno, ownership always transfers.
    // Copy the entire mbuf chain now. Never wait for USB or hold an mbuf
    // while the host is idle. TX counters advance on bulk IN completion.
    UInt32 outputPacket(mbuf_t packet, void *) override
    {
        using namespace PongNet;
        if (awdl && !awdlOutput) { freePacket(packet); return UInt32(ENETDOWN); }
        if (station) return UInt32(awdl ? awdlOutput(packet) : pong_wifi_output(packet));
        __atomic_fetch_add(&txPackets, 1u, __ATOMIC_RELAXED);
        int result = 0;
        uint64_t epoch = current();
        const size_t n = mbuf_pkthdr_len(packet);
        if (forced) result = 0;
        else if (!active(epoch)) result = ENETDOWN;
        else if (n < 14 || n > kMaxFrame) result = EMSGSIZE;
        else if (Frame *f = reserve(net.tx, epoch)) {
            result = mbuf_copydata(packet, 0, n, f->data);
            commit(f, result ? kMaxFrame + 1 : unsigned(n));
            pong_usbirq_frame();
        } else result = ENOBUFS;
        if (result) add(net.txErrors);
        else if (stats) stats->outputPackets++;
        freePacket(packet);
        return UInt32(result);
    }
    IOReturn setPromiscuousMode(bool) override { return kIOReturnSuccess; }
    IOReturn setMulticastMode(bool) override { return kIOReturnSuccess; }
    IOReturn setMulticastList(IOEthernetAddress *, UInt32) override { return kIOReturnSuccess; }
    // Single writer after start. Interface input and link notifications
    // can enter BSD and IOService. Neither runs in the USB poll loop.
    bool link(unsigned speed)
    {
        if (speed) return setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, medium, speed);
        return setLinkStatus(kIONetworkLinkValid, nullptr);
    }
    __attribute__((noinline)) bool deliver(const PongNet::Frame *f, unsigned length)
    {
        mbuf_t packet = nullptr;
        unsigned chunks = 1;
        if (mbuf_allocpacket(MBUF_DONTWAIT, length + 2, &chunks, &packet)) return false;
        // Two bytes of headroom align IP after a 14-byte Ethernet header.
        auto data = static_cast<uint8_t *>(mbuf_data(packet)) + 2;
        if (chunks != 1 || mbuf_setdata(packet, data, length) || f->epoch != PongNet::current()) {
            mbuf_freem(packet);
            return false;
        }
        memcpy(data, f->data, length);
        mbuf_pkthdr_setlen(packet, length);
        if (stats) stats->inputPackets++;
        return netif->inputPacket(packet, length, 0, nullptr) != 0; // consumes it
    }
};

OSDefineMetaClassAndStructors(PongEthernet, IOEthernetController)

bool PongEthernet::start(IOService *provider)
{
    if (!IOEthernetController::start(provider)) return false;
    OSDictionary *media = OSDictionary::withCapacity(1);
    IONetworkMedium *autoMedium = IONetworkMedium::medium(station ? IOMediumType(kIOMediumIEEE80211Auto) : IOMediumType(kIOMediumEthernetAuto), station ? kStationRate : PongNet::kHighRate);
    bool ok = media && autoMedium && IONetworkMedium::addMedium(media, autoMedium) && publishMediumDictionary(media);
    medium = ok ? IONetworkMedium::getMediumWithType(getMediumDictionary(), autoMedium->getType()) : nullptr;
    OSSafeReleaseNULL(autoMedium);
    OSSafeReleaseNULL(media);
    if (station) {
        ok = ok && setProperty("IOBuiltin",true) &&
             setProperty("IOClassNameOverride","IO80211Controller");
    }
    if (ok && medium && setSelectedMedium(medium) && setLinkStatus(kIONetworkLinkValid, nullptr) &&
        attachInterface(&netif, !station)) {
        if (auto data = netif->getNetworkData(kIONetworkStatsKey))
            stats = static_cast<IONetworkStats *>(const_cast<void *>(data->getBuffer()));
        if (station) {
            if (awdl) {
                netif->setProperty("IOClassNameOverride","IO80211P2PInterface");
                netif->setProperty("IO80211VirtualInterfaceRole","AirLink");
            } else netif->setProperty("IO80211InterfaceRole","Infrastructure");
            // UniXNU's existing per-service IOKit policy. Only the stock
            // macOS broker needs to open this interface. Check root again
            // on open and on every Apple80211 request.
            netif->setProperty("NativeSandboxGrantProcess",awdl ? "airportd,wifip2pd" : "airportd");
            netif->registerService();
        }
        return true;
    }
    IOEthernetController::stop(provider);
    return false;
}

namespace {

PongEthernet *gController;     // started en0 controller, never stopped
uint64_t gNamedMs;             // first uptime the interface had a BSD name
uint64_t gClockMs;             // first uptime IOTimeSyncClockManager was registered
int gNamedBy;                  // 0 unnamed, 1 observed, 2 kernel request succeeded
int gFallbackResult = -1;      // IONetworkStack setProperties result of the fallback, -1 not tried

struct Sample {
    char name[16];
    int unit, builtin, primary;
    uint32_t ifflags, inet, inet6, link;
    uint8_t lladdr[6];
    int mgr, registered, resource;
    uint64_t clockID;
    uint32_t domain;
    int attached, lladdrOK;
    uint32_t clients;
    uint32_t busy;
};

int boolProperty(IORegistryEntry *entry, const char *key)
{
    OSObject *value = entry->copyProperty(key);
    const int result = value == nullptr ? -1 : value == kOSBooleanTrue ? 1 : 0;
    OSSafeReleaseNULL(value);
    return result;
}

uint32_t countFamily(ifnet_t ifp, sa_family_t family)
{
    ifaddr_t *list = nullptr;
    uint32_t n = 0;
    if (ifnet_get_address_list_family(ifp, &list, family) == 0 && list) {
        while (list[n]) n++;
        ifnet_free_address_list(list);
    }
    return n;
}

IOService *copyClockManager()
{
    // The manager starts on IOTimeSyncRootService and registers itself only once it found a clock: look under the root.
    OSDictionary *matching = IOService::serviceMatching("IOTimeSyncRootService");
    IOService *root = matching ? IOService::copyMatchingService(matching) : nullptr;
    OSSafeReleaseNULL(matching);
    IOService *found = nullptr;
    if (OSIterator *clients = root ? root->getClientIterator() : nullptr) {
        while (OSObject *client = clients->getNextObject()) {
            if (client->metaCast("IOTimeSyncClockManager")) {
                found = static_cast<IOService *>(client);
                found->retain();
                break;
            }
        }
        clients->release();
    }
    OSSafeReleaseNULL(root);
    return found;
}

void sample(Sample &s)
{
    memset(&s, 0, sizeof s);
    PongEthernet *c = gController;
    IONetworkInterface *netif = c->netif;
    s.unit = s.builtin = s.primary = -1;
    OSObject *value = netif->copyProperty("BSD Name");
    if (OSString *bsd = OSDynamicCast(OSString, value)) strlcpy(s.name, bsd->getCStringNoCopy(), sizeof s.name);
    OSSafeReleaseNULL(value);
    value = netif->copyProperty("IOInterfaceUnit");
    if (OSNumber *unit = OSDynamicCast(OSNumber, value)) s.unit = static_cast<int>(unit->unsigned32BitValue());
    OSSafeReleaseNULL(value);
    s.builtin = boolProperty(netif, "IOBuiltin");
    s.primary = boolProperty(netif, "IOPrimaryInterface");
    value = c->copyProperty("IOLinkStatus");
    if (OSNumber *status = OSDynamicCast(OSNumber, value)) s.link = status->unsigned32BitValue();
    OSSafeReleaseNULL(value);
    value = netif->copyProperty("IOInterfaceState");
    if (OSNumber *state = OSDynamicCast(OSNumber, value))
        s.attached = (state->unsigned32BitValue() & kIONetworkInterfaceRegisteredState) != 0;
    OSSafeReleaseNULL(value);
    ifnet_t ifp = nullptr;
    if (s.name[0] && ifnet_find_by_name(s.name, &ifp) == 0 && ifp) {
        s.ifflags = ifnet_flags(ifp);
        s.lladdrOK = ifnet_lladdr_copy_bytes(ifp, s.lladdr, sizeof s.lladdr) == 0;
        s.inet = countFamily(ifp, AF_INET);
        s.inet6 = countFamily(ifp, AF_INET6);
        ifnet_release(ifp);
    }
    if (IOService *mgr = copyClockManager()) {
        s.mgr = 1;
        s.registered = (mgr->getState() & kIOServiceRegisteredState) ? 1 : 0;
        value = mgr->copyProperty("TimeSyncTimeClockID");
        if (OSNumber *id = OSDynamicCast(OSNumber, value)) s.clockID = id->unsigned64BitValue();
        OSSafeReleaseNULL(value);
        value = mgr->copyProperty("TimeSyncTimeCoreAudioClockDomain");
        if (OSNumber *domain = OSDynamicCast(OSNumber, value)) s.domain = domain->unsigned32BitValue();
        OSSafeReleaseNULL(value);
        if (OSIterator *clients = mgr->getClientIterator()) {
            while (OSObject *client = clients->getNextObject()) {
                if (client->metaCast("IOUserClient")) s.clients++;
            }
            clients->release();
        }
        mgr->release();
    }
    if (OSObject *resource = IOService::getResourceService()->copyProperty("IOTimeSyncClockManager")) {
        s.resource = 1;
        resource->release();
    }
    s.busy = IOService::getPlatform() ? IOService::getPlatform()->getBusyState() : 0xffffffffu;
}

void print(const Sample &s, uint64_t now)
{
    // findTimeSyncTimeClockID, 0xb105b94..0xb105bd8. Only the high 24 MAC bits survive.
    constexpr uint64_t prefix = (uint64_t(kAddress[0]) << 56) | (uint64_t(kAddress[1]) << 48) |
                                (uint64_t(kAddress[2]) << 40);
    const char *idKind = !s.clockID ? "none" :
        (s.clockID & 0xffffff000000ffffULL) == prefix ? "prefix" : "other";
    static const char *const by[] = {"-", "observed", "kernel-request-ok"};
    IOLog("pong-eth: t=%llus %s unit=%d builtin=%d primary=%d bsd=%d if=0x%x llok=%d lladdr=%02x:%02x:%02x:%02x:%02x:%02x inet=%u inet6=%u "
          "link=0x%x en=%u tx=%u named=%llums/%s fb=%d\n",
          now / 1000, s.name[0] ? s.name : "-", s.unit, s.builtin, s.primary, s.attached, s.ifflags, s.lladdrOK,
          s.lladdr[0], s.lladdr[1],
          s.lladdr[2], s.lladdr[3], s.lladdr[4], s.lladdr[5], s.inet, s.inet6, s.link,
          __atomic_load_n(&gController->enables, __ATOMIC_RELAXED),
          __atomic_load_n(&gController->txPackets, __ATOMIC_RELAXED), gNamedMs, by[gNamedBy], gFallbackResult);
    IOLog("pong-eth: t=%llus timesync mgr=%d reg=%d res=%d id=0x%016llx/%s domain=0x%08x uc=%u clock=%llums busy=%u\n",
          now / 1000, s.mgr, s.registered, s.resource, s.clockID, idKind, s.domain, s.clients, gClockMs,
          s.busy);
}

// What keeps IOKit from going quiet: up to 8 busy services none of whose clients is busy.
void listBusy(uint64_t now)
{
    IORegistryIterator *iter = IORegistryIterator::iterateOver(gIOServicePlane, kIORegistryIterateRecursively);
    if (!iter) return;
    unsigned shown = 0, total = 0, visited = 0;
    bool incomplete = false;
    while (IORegistryEntry *entry = iter->getNextObject()) {
        if (++visited > 2048) break;
        IOService *service = OSDynamicCast(IOService, entry);
        if (!service || !service->getBusyState()) continue;
        bool busyChild = false;
        if (OSIterator *clients = service->getClientIterator()) {
            while (OSObject *client = clients->getNextObject()) {
                IOService *child = OSDynamicCast(IOService, client);
                if (child && child->getBusyState()) { busyChild = true; break; }
            }
            if (!clients->isValid()) incomplete = true;
            clients->release();
        } else {
            incomplete = true;
            continue;
        }
        if (busyChild) continue;
        total++;
        if (shown < 8) {
            shown++;
            IOLog("pong-eth: t=%llus busy %s/%s %u\n", now / 1000, service->getMetaClass()->getClassName(),
                  service->getName(), service->getBusyState());
        }
    }
    const bool partial = incomplete || visited > 2048 || !iter->isValid();
    iter->release();
    IOLog("pong-eth: t=%llus busy leaves %u%s\n", now / 1000, total, partial ? " partial" : "");
}

// IONetworkStack::setProperties from the kernel task: register the interface with unit 0 (kIONetworkStackRegisterInterfaceWithUnit).
int nameFromKernel()
{
    OSDictionary *matching = IOService::serviceMatching("IONetworkStack");
    IOService *stack = matching ? IOService::waitForMatchingService(matching, 5ULL * NSEC_PER_SEC) : nullptr;
    OSSafeReleaseNULL(matching);
    if (!stack) return 0x1000;
    const uint64_t entryID = gController->netif->getRegistryEntryID();
    OSDictionary *command = OSDictionary::withCapacity(3);
    OSNumber *kind = OSNumber::withNumber(0ULL, 32);
    OSNumber *unit = OSNumber::withNumber(0ULL, 32);
    OSData *id = OSData::withBytes(&entryID, sizeof entryID);
    int result = 0x1001;
    if (command && kind && unit && id && command->setObject("IONetworkStackUserCommand", kind) &&
        command->setObject("IOInterfaceUnit", unit) && command->setObject("IORegistryEntryID", id)) {
        result = static_cast<int>(stack->setProperties(command) & 0x3fff);
    }
    OSSafeReleaseNULL(id);
    OSSafeReleaseNULL(unit);
    OSSafeReleaseNULL(kind);
    OSSafeReleaseNULL(command);
    stack->release();
    return result;
}

int publish(unsigned mode)
{
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) return 2;
    pong_ethernet_static_init();
    if (OSMetaClass::postModLoad(handle) != kOSReturnSuccess) return 3;

    // A nub with "built-in" (a device tree Ethernet node has it): the interface takes IOBuiltin from its controller's
    // provider, InterfaceNamer and TimeSync's first pass prefer built-in interfaces, and the stack marks unit 0 primary.
    IOService *resources = IOService::getResourceService();
    IOService *nub = OSTypeAlloc(IOService);
    OSDictionary *props = OSDictionary::withCapacity(1);
    if (!resources || !nub || !props || !props->setObject("built-in", kOSBooleanTrue) || !nub->init(props)) {
        OSSafeReleaseNULL(props);
        OSSafeReleaseNULL(nub);
        return 4;
    }
    props->release();
    nub->setName("pong-ethernet");
    if (!nub->attach(resources)) {
        nub->release();
        return 5;
    }
    PongEthernet *controller = OSTypeAlloc(PongEthernet);
    if (!controller || !controller->init(nullptr)) {
        OSSafeReleaseNULL(controller);
        nub->detach(resources);
        nub->release();
        return 6;
    }
    controller->forced = mode == 2;
    if (!controller->attach(nub)) {
        controller->release();
        nub->detach(resources);
        nub->release();
        return 7;
    }
    if (!controller->start(nub)) {
        controller->detach(nub);
        controller->release();
        nub->detach(resources);
        nub->release();
        return 8;
    }
    controller->registerService();
    gController = controller;   // keeps the reference
    nub->release();             // the registry keeps the nub
    return 0;
}

int bringUp(unsigned mode)
{
    const OSReturn loaded = OSKextLoadKextWithIdentifier("com.apple.iokit.IONetworkingFamily");
    if (loaded != kOSReturnSuccess) {
        IOLog("pong-eth: family load failed 0x%x\n", static_cast<unsigned>(loaded));
        return 1;
    }
    // Hold the registered family through construction, as in PongSoftwareAES.cpp.
    const OSSymbol *name = OSSymbol::withCStringNoCopy("IOEthernetController");
    if (!name) return 9;
    const OSMetaClass *eth = OSMetaClass::copyMetaClassWithName(name);
    name->release();
    if (!eth) return 9;
    const OSMetaClass *net = eth->getSuperClass();
    const bool valid = eth == &IOEthernetController::gMetaClass && eth->getClassSize() == sizeof(IOEthernetController) &&
                       net == &IONetworkController::gMetaClass && net->getClassSize() == sizeof(IONetworkController) &&
                       net->getSuperClass() == IOService::metaClass;
    const int result = valid ? publish(mode) : 9;
    eth->releaseMetaClass();
    return result;
}

void networkWorker(void *arg, wait_result_t)
{
    using namespace PongNet;
    auto c = static_cast<PongEthernet *>(arg);
    unsigned published = 0;
    uint64_t reportAt = 0;
    char previous[384] = {};
    constexpr unsigned kBatch = 32;
    while (true) {
        const unsigned seen = pong_usbnet_seen(); // before looking at anything: see PongBell.h
        uint64_t epoch = current();
        unsigned speed = (epoch & kEnabled) ? (c->forced ? kHighRate : unsigned(epoch & kSpeed)) : 0;
        if (speed != published && c->link(speed)) published = speed;
        unsigned done = 0, len;
        for (; done < kBatch; ++done) {
            Frame *f = front(net.rx, len);
            if (!f) break;
            if (published && active(epoch) && epoch == f->epoch && len >= 14 && len <= kMaxFrame && c->deliver(f, len)) {
                add(net.rxFrames);
                add(net.rxBytes, len);
            } else add(net.rxErrors);
            pop(net.rx, f);
        }
        uint64_t now = uptimeMs();
        if (now >= reportAt) {
            reportAt = now + 250;
            char text[sizeof previous];
#define SNAP(field) __atomic_load_n(&net.field, __ATOMIC_RELAXED)
            snprintf(text, sizeof text, "alt=%u enabled=%u link=%u bps=%u notify=%u req=%u last=0x%x "
                     "tx=%llu txBytes=%llu txErr=%llu rx=%llu rxBytes=%llu rxErr=%llu outNTB=%u badNTB=%u",
                     !!(epoch & kSpeed), !!(epoch & kEnabled), !!published, published,
                     SNAP(notified), SNAP(requests), SNAP(lastRequest), SNAP(txFrames), SNAP(txBytes),
                     SNAP(txErrors), SNAP(rxFrames), SNAP(rxBytes), SNAP(rxErrors), SNAP(receivedBlocks), SNAP(badBlocks));
#undef SNAP
            if (strcmp(previous, text) && c->setProperty("PongNet", text)) strlcpy(previous, text, sizeof previous);
        }
        // Sleep until the USB worker has put in a frame, or the link has changed. Once a second for the text above.
        const bool more = done == kBatch || (pong_usbnet_want() && front(net.rx, len));
        pong_usbnet_rest(seen, published ? 2 : 20, more ? 0 : speed != published ? 20 : 1000);
    }
}

void worker(void *, wait_result_t)
{
    unsigned mode = 0, nameAfter = 0;
    PE_parse_boot_argn("pong-eth", &mode, sizeof mode);
    PE_parse_boot_argn("pong-eth-name", &nameAfter, sizeof nameAfter);
    const int error = bringUp(mode);
    if (error) {
        IOLog("pong-eth: not started (step %d)\n", error);
        // Repeat after the early log has wrapped, without retrying initialization.
        if (uptimeMs() < 300000) {
            IOSleep(300000);
            IOLog("pong-eth: startup failed at step %d\n", error);
        }
        thread_terminate(current_thread());
        return;
    }
    IOLog("pong-eth: en0 controller up, mode %u, lladdr %02x:%02x:%02x:%02x:%02x:%02x, kernel naming after %us\n", mode,
          kAddress[0], kAddress[1], kAddress[2], kAddress[3], kAddress[4], kAddress[5], nameAfter);
    thread_t thread = nullptr;
    if (kernel_thread_start(networkWorker, gController, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else IOLog("pong-eth: network worker creation failed\n");
    // Sample every 5 s. Avoid a console heartbeat faster than pong-quiet=75.
    static const uint32_t checkpoints[] = {100, 200, 300, 450, 585};
    unsigned next = 0, busyLists = 0;
    while (next < sizeof checkpoints / sizeof checkpoints[0]) {
        IOSleep(5000);
        const uint64_t now = uptimeMs();
        Sample s;
        sample(s);
        if (s.name[0] && !gNamedMs) {
            gNamedMs = now;
            if (!gNamedBy) gNamedBy = 1;
        }
        if (s.registered && !gClockMs) gClockMs = now;
        if (!s.name[0] && nameAfter && gFallbackResult < 0 && now >= nameAfter * 1000ULL) {
            gFallbackResult = nameFromKernel();
            if (gFallbackResult == 0) gNamedBy = 2;
            IOLog("pong-eth: t=%llus kernel naming result 0x%x\n", now / 1000, gFallbackResult);
            continue;
        }
        bool checkpoint = false;
        while (next < sizeof checkpoints / sizeof checkpoints[0] && now >= checkpoints[next] * 1000ULL) {
            checkpoint = true;
            next++;
        }
        if (checkpoint) print(s, now);
        // Not registered yet: show what keeps IOKit busy, at 100 s and at 300 s.
        if (!s.registered && ((busyLists == 0 && now >= 100000) || (busyLists == 1 && now >= 300000))) {
            busyLists++;
            if (s.busy && s.busy != 0xffffffffu) listBusy(now);
        }
    }
    thread_terminate(current_thread());
}

}  // namespace

// Board entry, run once after IOKitBSDInit (PongSoftwareAES.cpp's probe calls it): pong-eth=1 or 2.
extern "C" void pong_ethernet_probe(void)
{
    static unsigned launched;
    unsigned mode = 0;
    if (!PE_parse_boot_argn("pong-eth", &mode, sizeof mode) || (mode != 1 && mode != 2)) return;
    if (__atomic_exchange_n(&launched, 1u, __ATOMIC_ACQ_REL)) return;
    thread_t thread = nullptr;
    if (kernel_thread_start(worker, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else IOLog("pong-eth: worker creation failed\n");
}

// Run on the Wi-Fi dispatcher. PongEthernet's initializer and family
// validation ran once for USB. Keep both controllers until shutdown.
static PongEthernet *wifiController;

extern "C" int pong_wifi_port(const uint8_t *address)
{
    ifnet_t ifp = nullptr;
    uint8_t seen[6];
    if (!wifiController) {
        // Leave both units to InterfaceNamer. Don't race the TimeSync port.
        if (ifnet_find_by_name("en0", &ifp)) return EAGAIN;
        int rc = ifnet_lladdr_copy_bytes(ifp, seen, sizeof seen);
        ifnet_release(ifp);
        if (rc || memcmp(seen, kAddress, sizeof seen)) return EEXIST;
        if (!ifnet_find_by_name("en1", &ifp)) {
            ifnet_release(ifp);
            return EEXIST;
        }
        IOService *resources = IOService::getResourceService();
        IOService *nub = OSTypeAlloc(IOService);
        if (!resources || !nub || !nub->init(nullptr)) {
            OSSafeReleaseNULL(nub);
            return ENOMEM;
        }
        char location[] = "Wi-Fi";
        nub->setName("pong-wifi");
        if (!nub->setProperty("built-in", kOSBooleanTrue) ||
            !nub->setProperty("New Interface Detected Action", "Configure") ||
            !nub->setProperty("location", location, sizeof location) || !nub->attach(resources)) {
            nub->release();
            return EIO;
        }
        auto c = OSTypeAlloc(PongEthernet);
        if (c && c->init(nullptr)) {
            c->station = true;
            memcpy(c->stationAddress, address, sizeof seen);
            if (c->attach(nub)) {
                if (c->start(nub)) {
                    wifiController = c;
                    c->registerService();
                    nub->release();
                    IOLog("PongWifi: Apple80211 published, waiting for InterfaceNamer\n");
                    return EAGAIN;
                }
                c->detach(nub);
            }
        }
        OSSafeReleaseNULL(c);
        nub->detach(resources);
        nub->release();
        return EIO;
    }

    auto netif = wifiController->netif;
    OSObject *value = netif->copyProperty("BSD Name");
    auto name = OSDynamicCast(OSString, value);
    int rc = !name ? EAGAIN : strcmp(name->getCStringNoCopy(), "en1") ? EEXIST : 0;
    OSSafeReleaseNULL(value);
    if (rc) return rc;
    value = netif->copyProperty("IOInterfaceState");
    auto bits = OSDynamicCast(OSNumber, value);
    bool ready = bits && (bits->unsigned32BitValue() & kIONetworkInterfaceRegisteredState);
    OSSafeReleaseNULL(value);
    if (!ready || ifnet_find_by_name("en1", &ifp)) return EAGAIN;
    rc = ifnet_lladdr_copy_bytes(ifp, seen, sizeof seen);
    ifnet_release(ifp);
    if (rc || memcmp(seen, address, sizeof seen)) return EADDRNOTAVAIL;
    IOLog("PongWifi: en1 registered builtin=%d location=%u MAC match\n",
          boolProperty(netif, "IOBuiltin"), unsigned(netif->getProperty("IOLocation") != nullptr));
    return 0;
}

extern "C" bool pong_wifi_carrier(bool active)
{
    return wifiController && wifiController->link(active ? kStationRate : 0);
}

extern "C" bool pong_wifi_input(mbuf_t m, unsigned length)
{
    if (wifiController->stats) wifiController->stats->inputPackets++;
    return wifiController->netif->inputPacket(m, length, 0, nullptr) != 0;
}

// Up to so many packets of a kind (mbuf_traffic_class_t) that macOS has waiting, a list.
extern "C" mbuf_t pong_wifi_take(unsigned kind, unsigned most)
{
    static constexpr IOMbufServiceClass kinds[] = {kIOMbufServiceClassBE, kIOMbufServiceClassBK, kIOMbufServiceClassVI, kIOMbufServiceClassVO};
    static_assert(MBUF_TC_BE == 0 && MBUF_TC_BK == 1 && MBUF_TC_VI == 2 && MBUF_TC_VO == 3);
    mbuf_t first = nullptr;
    uint32_t n = 0;
    if (kind > 3 || wifiController->netif->dequeueOutputPacketsWithServiceClass(most, kinds[kind], &first, nullptr, &n) != kIOReturnSuccess) return nullptr;
    if (wifiController->stats) wifiController->stats->outputPackets += n;
    return first;
}

extern "C" void pong_wifi_flush(void)
{
    wifiController->netif->flushOutputQueue();
}

// kern.pong_awdl=1 (Wifi/drivers/PongWifi/Awdl.cpp): awdl0 as in UniXNU's ShengEthernet.cpp, but made only now. It stays until the next
// reboot, so nothing here is ever taken back.
static PongEthernet *awdlController;
static bool awdlOn, awdlLinked;
static void awdlLink() { if (awdlController) awdlController->link(awdlOn && awdlLinked ? kStationRate : 0); }
static void awdlEnabled(bool on)
{
    awdlOn = on;
    if (__atomic_load_n(&pong_awdl, __ATOMIC_ACQUIRE)) sheng_wifi_awdl_radio_power(on);
    awdlLink();
}

extern "C" bool pong_awdl_port(uint8_t address[6])
{
    if (!wifiController) return false;
    memcpy(address, wifiController->stationAddress, 6);
    if (awdlController) return true;
    IOService *resources = IOService::getResourceService();
    auto c = OSTypeAlloc(PongEthernet);
    if (resources && c && c->init(nullptr)) {
        c->station = c->awdl = true;
        memcpy(c->stationAddress, address, 6);
        c->stationAddress[0] = uint8_t(((address[0] ^ 4) & 0xfc) | 2);   // nw_p2p_derive_mac(address, 1)
        if (c->attach(resources)) {
            if (c->start(resources)) {
                awdlController = c;
                c->registerService();
                return true;
            }
            c->detach(resources);
        }
    }
    OSSafeReleaseNULL(c);
    return false;
}

// Apple's daemon for AWDL looks at en1 too. It may while the switch is on.
extern "C" void pong_awdl_port_grant(bool on)
{
    if (wifiController) wifiController->netif->setProperty("NativeSandboxGrantProcess", on ? "airportd,wifip2pd" : "airportd");
}

extern "C" bool pong_awdl_port_attach(int (*output)(mbuf_t), int (*)(unsigned long, void *), AirAnswer answer)
{
    if (!awdlController || !output) return false;
    awdlAnswer = answer;
    awdlOutput = output;
    return true;
}
extern "C" void pong_awdl_port_link(bool up) { awdlLinked = up; awdlLink(); }
extern "C" ifnet_t pong_awdl_port_ifnet(void) { return awdlController ? awdlController->netif->getIfnet() : nullptr; }
extern "C" bool pong_awdl_port_mac(uint8_t out[6])
{
    if (!awdlController) return false;
    memcpy(out, awdlController->stationAddress, 6);
    return true;
}
extern "C" void pong_awdl_port_post_event(uint32_t code, const void *data, size_t length) { AwdlPipe::tell(code, data, length); }
