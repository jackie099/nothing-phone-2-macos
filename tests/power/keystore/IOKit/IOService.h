// As much of IOKit as NativeKeyStoreEvents.cpp uses. From UniXNU's test of the same service.
#pragma once
#include <cstdio>
#include <cstring>
#include <unistd.h>
#include <cstdint>
#include <cstddef>
using UInt32 = uint32_t;
using task_t = void *;
using IOReturn = int;
constexpr IOReturn kIOReturnSuccess = 0;
constexpr IOReturn kIOReturnNotReady = -7;
constexpr IOReturn kIOReturnBadArgument = -8;
constexpr IOReturn kIOReturnNoSpace = -9;
constexpr IOReturn kIOReturnNoMemory = -10;
constexpr IOReturn kIOReturnError = -11;
constexpr IOReturn kIOReturnVMError = -12;
class OSDictionary {};
class OSObject { public: virtual ~OSObject() = default; void release() { delete this; } };
// Outputs over 4096 bytes: the kernel hands over a descriptor that nobody has wired, and panics when it is written like that.
class IOMemoryDescriptor {
public:
    uint8_t bytes[32768] = {}; size_t length = sizeof bytes; int wired = 0, prepares = 0; IOReturn refuse = 0; size_t most = sizeof bytes;
    size_t getLength() const { return length; }
    IOReturn prepare() { if (refuse) return refuse; ++wired; ++prepares; return kIOReturnSuccess; }
    IOReturn complete() { if (--wired < 0) { fputs("panic: complete without prepare\n", stderr); _exit(42); } return kIOReturnSuccess; }
    size_t writeBytes(size_t at, const void *p, size_t n) {
        if (!wired) { fputs("panic: IOGMD: not wired for the IODMACommand\n", stderr); _exit(42); }
        if (n > most) n = most;
        if (at + n > length) { fputs("write past the end\n", stderr); _exit(43); }
        memcpy(bytes + at, p, n); return n; }
};
struct IOExternalMethodArguments {
    const uint64_t *scalarInput; uint32_t scalarInputCount; uint64_t *scalarOutput; uint32_t scalarOutputCount;
    void *structureOutput; uint32_t structureOutputSize;
    IOMemoryDescriptor *structureOutputDescriptor = nullptr; uint32_t structureOutputDescriptorSize = 0;
    const void *structureInput = nullptr; uint32_t structureInputSize = 0;
};
struct IOExternalMethodDispatch {};
class IOService;
class IOUserClient : public OSObject {
public:
    bool terminated = false, started = false;
    virtual bool initWithTask(task_t, void *, UInt32, OSDictionary *) { return true; }
    bool attach(IOService *) { return true; }
    void detach(IOService *) {}
    virtual bool start(IOService *) { started = true; return true; }
    void terminate() { terminated = true; }
    virtual IOReturn clientClose() { return kIOReturnSuccess; }
    virtual IOReturn externalMethod(uint32_t, IOExternalMethodArguments *, IOExternalMethodDispatch * = nullptr,
                                    OSObject * = nullptr, void * = nullptr) = 0;
};
#define OSDeclareDefaultStructors(name)
#define OSDefineMetaClassAndStructors(name, base)
class IOService : public OSObject {
public:
    bool baseOK = true;
    unsigned properties = 0, failProperty = 0, publications = 0, stops = 0;
    virtual bool start(IOService *) { return baseOK; }
    virtual void stop(IOService *) { ++stops; }
    void setName(const char *) {}
    bool setProperty(const char *, bool) { return ++properties != failProperty; }
    void registerService() { ++publications; }
    virtual IOReturn newUserClient(task_t, void *, UInt32, OSDictionary *, IOUserClient **) = 0;
    virtual IOReturn newUserClient(task_t, void *, UInt32, IOUserClient **) = 0;
};
