/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include <sys/kauth.h>
#include <sys/errno.h>
extern bool pong_usb_active(void);
extern int pong_panel_get(int);
extern unsigned pong_dpu_level(void);
extern int pong_dpu_request(unsigned);
extern int pong_dpu_format(char *, size_t);
extern int pong_dpu_auto(int);
extern int pong_dpu_climb(char *, size_t);
static int sysctl_pong_dpu SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int value = (int)pong_dpu_level();
    int error = sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    // 8 and 9 only switch early flips off and on, at any level.
    // 10/11, 60..120 and 200..286 set the display clock (PongVsync.h).
    if (value >= 8 && value <= 286) return pong_dpu_request((unsigned)value);
    if (value < 0 || value > 4) return EINVAL;
    if (value && !pong_usb_active()) return ENOTCONN;
    // Panel modes, sleep and the power key no longer exclude any level: the
    // panel worker holds the climb back while the panel is dark. A stopped
    // worker (state -1) keeps the copied path until the next boot.
    if (value && pong_panel_get(4) < 0) return EIO;
    return pong_dpu_request((unsigned)value);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_dpu, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_dpu, "I", "Pong 0 GOP 1 survey 2 latch GOP 3 translated GOP 4 WS");
static int sysctl_pong_dpu_auto SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int value = pong_dpu_auto(-1);
    int error = sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    if (value < 0) return EINVAL;
    if (value && pong_panel_get(4) < 0) return EIO;
    return pong_dpu_auto(value);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_dpu_auto, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_dpu_auto, "I", "1 climb to zero-copy by itself and retry, 0 stay at the present level");
extern int pong_ltpo_mode(void);
extern int pong_ltpo_request(int);
static int sysctl_pong_ltpo SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int value = pong_ltpo_mode();
    int error = sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    return pong_ltpo_request(value);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_ltpo, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_ltpo, "I", "Panel refresh while idle: 0 always 120 Hz, 1/10/60 slow down but not below, 201/210/260 straight to 1/10/60 Hz");
static int sysctl_pong_dpu_stats SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    char line[2304];
    if (!req->oldptr) return SYSCTL_OUT(req, NULL, sizeof(line));
    int n = arg2 ? pong_dpu_climb(line,sizeof(line)) : pong_dpu_format(line,sizeof(line));
    if (n < 0 || (size_t)n >= sizeof(line)) return EOVERFLOW;
    return SYSCTL_OUT(req, line, (size_t)n + 1);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_dpu_stats, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_dpu_stats, "A", "Pong display handoff and latch counters");
SYSCTL_PROC(_kern, OID_AUTO, pong_dpu_climb, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 1, sysctl_pong_dpu_stats, "A", "Automatic zero-copy climb, display sleep hold and last refusal");

// The GPU driver asks for the first one from WindowServer, hence readable by all.
extern int pong_ubwc(int);
extern int pong_ubwc_format(char *, size_t);
static int sysctl_pong_ubwc SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    int value = pong_ubwc(-1);
    int error = sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    if (value < 0) return EINVAL;
    return pong_ubwc(value);
}
SYSCTL_PROC(_hw, OID_AUTO, unixnu_dpu_ubwc_scanout, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_ubwc, "I", "Compressed front buffers: 0 off, 2 WindowServer");
static int sysctl_pong_ubwc_stats SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    char line[256];
    if (!req->oldptr) return SYSCTL_OUT(req, NULL, sizeof(line));
    int n = pong_ubwc_format(line,sizeof(line));
    if (n < 0 || (size_t)n >= sizeof(line)) return EOVERFLOW;
    return SYSCTL_OUT(req, line, (size_t)n + 1);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_ubwc_stats, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_ubwc_stats, "A", "Pong compressed front buffer counters");

/* pong-door begin: DEV images made with pong-loop --door only. loop.py adds this and takes it out again; --full refuses it.
 *
 * kern.pong_door lets root put code into a fixed arena inside this kernel's text and lead single functions of our drivers
 * there (tools/pong-patch). The arena stays read-only and executable for everybody: bytes go in through a per-CPU copy window,
 * a short-lived second mapping of the same page. Every redirected instruction must hold the word that the caller expects, the
 * new word must be a branch into the part of the arena that is already filled, and a commit names the complete set of
 * redirections, so an empty commit undoes everything. Code is only appended, never replaced, because it may be running. */
#include <mach/vm_types.h>
#include <mach/vm_prot.h>
#include <mach/vm_param.h>
#include <string.h>
extern char kernel_uuid_string[];
extern unsigned pmap_map_cpu_windows_copy(unsigned page, int prot, unsigned wimg);
extern void pmap_unmap_cpu_windows_copy(unsigned index);
extern vm_offset_t pmap_cpu_windows_copy_addr(int cpu, unsigned index);
extern uint64_t kvtophys(vm_offset_t va);
extern int cpu_number(void);
extern void _disable_preemption(void);
extern void _enable_preemption(void);
enum { DOOR_MAGIC = 0x52444f50, DOOR_TEXT = 512 << 10, DOOR_DATA = 64 << 10, DOOR_CHUNK = 16 << 10, DOOR_SITES = 256 };
extern unsigned char pong_door_text[];
__asm__(".section __TEXT,__text,regular,pure_instructions\n.globl _pong_door_text\n.p2align 14\n_pong_door_text:\n"
        ".fill 131072,4,0xd4200000\n");  // brk #0
unsigned char pong_door_data[DOOR_DATA] __attribute__((aligned(16384)));
static struct { unsigned magic, op, at, size; char uuid[40]; } door_head;
static struct { unsigned magic, version; uint64_t text, data; unsigned text_size, data_size, text_used, data_used, sites, commits; char uuid[40]; } door;
struct door_site { uint64_t va; unsigned old, now; };
static struct door_site door_sites[DOOR_SITES], door_next[DOOR_SITES];
static unsigned char door_chunk[DOOR_CHUNK];
static unsigned door_busy;

static void door_sync(vm_offset_t va, vm_size_t size)
{
    vm_offset_t end = va + size;
    for (vm_offset_t p = va & ~63ul; p < end; p += 64) __asm__ volatile("dc cvau, %0" :: "r"(p));
    __asm__ volatile("dsb ish");
    for (vm_offset_t p = va & ~63ul; p < end; p += 64) __asm__ volatile("ic ivau, %0" :: "r"(p));
    __asm__ volatile("dsb ish\nisb");
}
static int door_write(vm_offset_t va, const void *from, vm_size_t size)
{
    const unsigned char *src = from;
    for (vm_size_t done = 0; done < size;) {
        vm_offset_t to = va + done, in = to & PAGE_MASK;
        vm_size_t n = PAGE_SIZE - in;
        if (n > size - done) n = size - done;
        uint64_t pa = kvtophys(to);
        if (!pa) return EFAULT;
        _disable_preemption();
        unsigned window = pmap_map_cpu_windows_copy((unsigned)(pa >> PAGE_SHIFT), VM_PROT_READ | VM_PROT_WRITE, 2 /* VM_WIMG_DEFAULT */);
        vm_offset_t dst = pmap_cpu_windows_copy_addr(cpu_number(), window) + in;
        if (n == 4 && !(dst & 3)) __atomic_store_n((unsigned *)dst, *(const unsigned *)(const void *)(src + done), __ATOMIC_RELEASE);
        else memcpy((void *)dst, src + done, n);
        __asm__ volatile("dsb ish");
        pmap_unmap_cpu_windows_copy(window);
        _enable_preemption();
        done += n;
    }
    door_sync(va, size);
    return 0;
}
static struct door_site *door_find(uint64_t va)
{
    for (unsigned i = 0; i < door.sites; i++) if (door_sites[i].va == va) return &door_sites[i];
    return NULL;
}
static int door_commit(unsigned count)
{
    const uint64_t text = (uint64_t)pong_door_text;
    for (unsigned i = 0; i < count; i++) {
        struct door_site *s = &door_next[i], *was = door_find(s->va);
        const int64_t far = (int64_t)(s->va - text);
        if ((s->va & 3) || far < -(128ll << 20) || far >= 128ll << 20 || (far >= 0 && far < DOOR_TEXT) || !kvtophys(s->va)) return EINVAL;
        if ((was ? was->old : *(volatile unsigned *)s->va) != s->old) return ESTALE;
        if (s->now >> 26 != 5) return EINVAL;
        const uint64_t to = s->va + (uint64_t)((int64_t)(int)(s->now << 6) >> 4);
        if (to < text || to >= text + door.text_used) return EINVAL;
        for (unsigned k = 0; k < i; k++) if (door_next[k].va == s->va) return EINVAL;
    }
    int error = 0;
    for (unsigned i = 0; i < door.sites && !error; i++) {
        unsigned k = 0;
        while (k < count && door_next[k].va != door_sites[i].va) k++;
        if (k == count) error = door_write(door_sites[i].va, &door_sites[i].old, 4);
    }
    for (unsigned i = 0; i < count && !error; i++) error = door_write(door_next[i].va, &door_next[i].now, 4);
    if (error) return error;
    memcpy(door_sites, door_next, count * sizeof(*door_sites));
    door.sites = count;
    door.commits++;
    return 0;
}
static int door_request(struct sysctl_req *req)
{
    int error = SYSCTL_IN(req, &door_head, sizeof(door_head));
    if (error) return error;
    const unsigned size = door_head.size;
    if (door_head.magic != DOOR_MAGIC || req->newlen != sizeof(door_head) + size || size > DOOR_CHUNK) return EINVAL;
    if (strncmp(door_head.uuid, door.uuid, sizeof(door.uuid))) return ESTALE;
    if (door_head.op == 3) {
        if (size % sizeof(struct door_site) || size > sizeof(door_next)) return EINVAL;
        if (size && (error = SYSCTL_IN(req, door_next, size))) return error;
        return door_commit(size / sizeof(struct door_site));
    }
    if (door_head.op != 1 && door_head.op != 2) return EINVAL;
    const int data = door_head.op == 2;
    unsigned *used = data ? &door.data_used : &door.text_used;
    if (!size || (size & 3) || door_head.at != *used || size > (data ? DOOR_DATA : DOOR_TEXT) - *used) return EINVAL;
    if ((error = SYSCTL_IN(req, door_chunk, size))) return error;
    if (data) memcpy(pong_door_data + *used, door_chunk, size);
    else if ((error = door_write((vm_offset_t)pong_door_text + *used, door_chunk, size))) return error;
    *used += size;
    return 0;
}
static int sysctl_pong_door SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    if (__atomic_exchange_n(&door_busy, 1, __ATOMIC_ACQUIRE)) return EBUSY;
    door.magic = DOOR_MAGIC;
    door.version = 1;
    door.text = (uint64_t)pong_door_text;
    door.data = (uint64_t)pong_door_data;
    door.text_size = DOOR_TEXT;
    door.data_size = DOOR_DATA;
    strlcpy(door.uuid, kernel_uuid_string, sizeof(door.uuid));
    int error = 0;
    if (req->newptr) error = door_request(req);
    else error = SYSCTL_OUT(req, &door, sizeof(door));
    __atomic_store_n(&door_busy, 0, __ATOMIC_RELEASE);
    return error;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_door, CTLTYPE_OPAQUE | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_door, "S", "Pong dev image: replace functions of our drivers while the kernel runs");
/* pong-door end */
