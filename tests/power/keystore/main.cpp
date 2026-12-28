// Drives the user client of the key store; test.py reads what it prints.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include "NativeKeyStoreEvents.cpp"
static uint8_t identity[8] = {1, 2, 3, 4, 5, 6, 7, 8};
extern "C" { void native_keyevents_open_refused(void) {} bool native_aks_state_enabled(void) { return true; }
uint32_t native_aks_lock_state(void) { return 0; } void native_aks_call(uint32_t, int32_t) {} void native_aks_opened(void) {}
int native_aks_per_user_not_found(void) { return 1; }
void native_aks_call_detail(uint32_t, uint32_t, uint64_t, int32_t) {}
size_t native_aks_device_id(uint8_t *o, size_t) { memcpy(o, identity, 8); return 8; } }
static int call(IOUserClient *c, uint32_t sel, const uint64_t *in, uint32_t nin, uint64_t *out, uint32_t nout, const void *si, uint32_t nsi, void *so, uint32_t *nso) {
    IOExternalMethodArguments a{}; a.scalarInput = in; a.scalarInputCount = nin; a.scalarOutput = out; a.scalarOutputCount = nout;
    a.structureInput = si; a.structureInputSize = nsi; a.structureOutput = so; a.structureOutputSize = nso ? *nso : 0;
    int rc = static_cast<AppleKeyStoreUserClient *>(c)->externalMethod(sel, &a, nullptr, nullptr, nullptr);
    if (nso) *nso = a.structureOutputSize; return rc; }
static int big(IOUserClient *c, uint32_t sel, const uint64_t *in, uint32_t nin, uint64_t *out, uint32_t nout, const void *si, uint32_t nsi, IOMemoryDescriptor *d, uint32_t *got) {
    IOExternalMethodArguments a{}; a.scalarInput = in; a.scalarInputCount = nin; a.scalarOutput = out; a.scalarOutputCount = nout;
    a.structureInput = si; a.structureInputSize = nsi; a.structureOutputDescriptor = d;
    int rc = static_cast<AppleKeyStoreUserClient *>(c)->externalMethod(sel, &a, nullptr, nullptr, nullptr);
    *got = a.structureOutputDescriptorSize; return rc; }
static void hex(const uint8_t *p, size_t n) { for (size_t i = 0; i < n; ++i) printf("%02x", p[i]); }
// Every selector with many forms of arguments: no arguments, handles of the device and of users, with and without a password.
static void shapes(IOUserClient *c) {
    const int64_t handles[] = {0, 1, -1, -2, -3, -4, -5, -6, -7, -501, 501, 0xfffffffa, 0xfffffe0b};
    for (uint32_t sel = 0; sel < 256; ++sel) for (uint32_t nin = 0; nin <= 4; ++nin) for (uint32_t nout = 0; nout <= 2; ++nout)
        for (int64_t handle : handles) for (int pw = 0; pw < 2; ++pw) for (uint32_t room : {0u, 16u, 512u}) {
            uint64_t in[4] = {(uint64_t)handle, 6, 4, 1}, out[2] = {77, 77}; uint8_t so[512]; memset(so, 0xee, sizeof so); uint32_t n = room;
            int rc = call(c, sel, nin ? in : nullptr, nin, nout ? out : nullptr, nout, pw ? "1234" : nullptr, pw ? 4 : 0, room ? so : nullptr, &n);
            printf("%u %u %u %lld %d %u: %x %llu %llu %u ", sel, nin, nout, (long long)handle, pw, room, (unsigned)rc, (unsigned long long)out[0], (unsigned long long)out[1], n);
            if (!rc && n != room) hex(so, n);
            puts(""); } }
int main(int argc, char **argv) {
    IOService *s = native_keyevents_allocate(); IOUserClient *c = nullptr;
    if (s->newUserClient(nullptr, nullptr, 0, &c) || !c) return puts("open failed"), 1;
    const char *mode = argc > 1 ? argv[1] : ""; if (argc > 2) identity[0] = (uint8_t)atoi(argv[2]);
    if (!strcmp(mode, "shapes")) return shapes(c), 0;
    if (!strcmp(mode, "wrap") || !strcmp(mode, "unwrap")) {          // hex lines in, "result hex" lines out
        static char line[2048]; uint32_t sel = *mode == 'w' ? 10 : 11;
        while (fgets(line, sizeof line, stdin)) {
            uint8_t in[600], out[600]; uint32_t nin = 0, n = sizeof out; unsigned b; uint64_t bc[2] = {0, 6}, o[1] = {};
            for (char *p = line; sscanf(p, "%2x", &b) == 1; p += 2) in[nin++] = (uint8_t)b;
            int rc = call(c, sel, bc, 2, sel == 10 ? o : nullptr, sel == 10, in, nin, out, &n);
            printf("%x ", (unsigned)rc); if (!rc) hex(out, n); puts(""); }
        return 0; }
    if (!strcmp(mode, "big")) {          // the 32 KB buffer of libaks: always a descriptor
        uint64_t dev[2] = {0, 6}, o[1] = {}; uint32_t n = 0, m = 0;
        for (uint32_t sel : {31u, 17u, 35u, 23u}) {
            IOMemoryDescriptor d; int rc = big(c, sel, dev, 1, nullptr, 0, nullptr, 0, &d, &n);
            uint8_t so[512]; m = sizeof so; int small = call(c, sel, dev, 1, nullptr, 0, nullptr, 0, so, &m);
            printf("big %u %d\n", sel, !rc && !small && n && n == m && !memcmp(d.bytes, so, n) && d.prepares == 1 && !d.wired); }
        uint8_t key[40]; for (int i = 0; i < 40; ++i) key[i] = i;
        IOMemoryDescriptor w, u; int rw = big(c, 10, dev, 2, o, 1, key, 40, &w, &n), ru = big(c, 11, dev, 2, nullptr, 0, w.bytes, n, &u, &m);
        printf("big keys %d\n", !rw && !ru && n == 48 && m == 40 && !memcmp(u.bytes, key, 40) && w.prepares == 1 && !w.wired && u.prepares == 1 && !u.wired);
        IOMemoryDescriptor r; r.refuse = kIOReturnVMError; int rc = big(c, 31, dev, 1, nullptr, 0, nullptr, 0, &r, &n);
        IOMemoryDescriptor h; h.most = 16; int rh = big(c, 31, dev, 1, nullptr, 0, nullptr, 0, &h, &m);
        IOMemoryDescriptor t; t.length = 32; uint32_t k = 0; int rt = big(c, 31, dev, 1, nullptr, 0, nullptr, 0, &t, &k);
        printf("big errors %d\n", rc == kIOReturnVMError && !n && !r.wired && rh == kIOReturnVMError && !m && !h.wired && h.prepares == 1 && rt == kIOReturnNoSpace && !k && !t.prepares);
        return 0; }
    for (uint32_t sel = 0; sel < 256; ++sel) {          // what an unlock attempt with a password looks like
        uint64_t in[3] = {0, 1, 4}, out[2] = {}; uint8_t so[512]; uint32_t n = sizeof so; const char pw[] = "1234";
        printf("sel %u %x\n", sel, (unsigned)call(c, sel, in, 3, out, 1, pw, 4, so, &n)); }
    uint64_t dev[1] = {0}, user[1] = {(uint64_t)(int64_t)-501}, sys[1] = {(uint64_t)(int64_t)-6}, o[1] = {}; uint8_t st[512]; uint32_t n;
    printf("unlocked %x", call(c, 7, dev, 1, o, 1, nullptr, 0, nullptr, nullptr)); printf(" %llu\n", (unsigned long long)o[0]);
    n = 512; int r = call(c, 17, dev, 1, nullptr, 0, nullptr, 0, st, &n); printf("device %x ", (unsigned)r); hex(st, n); puts("");
    n = 512; printf("user %x\n", (unsigned)call(c, 17, user, 1, nullptr, 0, nullptr, 0, st, &n));
    n = 512; printf("system %x\n", (unsigned)call(c, 17, sys, 1, nullptr, 0, nullptr, 0, st, &n));
    for (int64_t handle : {0, -1, -3, -6, -501, 99}) {          // 99: called without a handle
        uint64_t in[1] = {(uint64_t)handle}; n = 512; r = call(c, 31, in, handle == 99 ? 0 : 1, nullptr, 0, nullptr, 0, st, &n);
        printf("config %lld %x ", (long long)handle, (unsigned)r); if (!r) hex(st, n); puts(""); }
    uint8_t key[40], back[512]; for (int i = 0; i < 40; ++i) key[i] = i; uint64_t bc[2] = {0, 6}; n = 512;
    r = call(c, 10, bc, 2, o, 1, key, 40, st, &n); printf("wrap %x %llu ", (unsigned)r, (unsigned long long)o[0]); hex(st, n); puts("");
    uint32_t m = 512; r = call(c, 11, bc, 2, nullptr, 0, st, n, back, &m); printf("unwrap %x %d\n", (unsigned)r, m == 40 && !memcmp(back, key, 40));
    st[12] ^= 1; m = 512; printf("damaged %x\n", (unsigned)call(c, 11, bc, 2, nullptr, 0, st, n, back, &m)); }
