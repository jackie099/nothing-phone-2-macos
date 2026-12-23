#include <kern/boot_progress.h>
/*
 * Copyright (c) 2000-2020 Apple, Inc. All rights reserved.
 *
 * @APPLE_OSREFERENCE_LICENSE_HEADER_START@
 *
 * This file contains Original Code and/or Modifications of Original Code
 * as defined in and that are subject to the Apple Public Source License
 * Version 2.0 (the 'License'). You may not use this file except in
 * compliance with the License. The rights granted to you under the License
 * may not be used to create, or enable the creation or redistribution of,
 * unlawful or unlicensed copies of an Apple operating system, or to
 * circumvent, violate, or enable the circumvention or violation of, any
 * terms of an Apple operating system software license agreement.
 *
 * Please obtain a copy of the License at
 * http://www.opensource.apple.com/apsl/ and read it before using this file.
 *
 * The Original Code and all software distributed under the License are
 * distributed on an 'AS IS' basis, WITHOUT WARRANTY OF ANY KIND, EITHER
 * EXPRESS OR IMPLIED, AND APPLE HEREBY DISCLAIMS ALL SUCH WARRANTIES,
 * INCLUDING WITHOUT LIMITATION, ANY WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE, QUIET ENJOYMENT OR NON-INFRINGEMENT.
 * Please see the License for the specific language governing rights and
 * limitations under the License.
 *
 * @APPLE_OSREFERENCE_LICENSE_HEADER_END@
 */
/* Changed in December 2026 for the port to the Nothing Phone (2): not the file as Apple published it (XNU 12377.121.6). */

#ifdef __x86_64__
#include <i386/mp.h>
#include <i386/cpu_data.h>
#include <i386/bit_routines.h>
#include <i386/machine_routines.h>
#include <i386/misc_protos.h>
#include <i386/serial_io.h>
#endif /* __x86_64__ */

#include <machine/machine_cpu.h>
#include <libkern/OSAtomic.h>
#include <vm/vm_kern_xnu.h>
#include <vm/vm_map.h>
#include <console/video_console.h>
#include <console/serial_protos.h>
#include <kern/startup.h>
#include <kern/thread.h>
#include <kern/cpu_data.h>
#include <kern/sched_prim.h>
#include <libkern/section_keywords.h>

#if __arm64__
#include <machine/machine_routines.h>
#include <arm/cpu_data_internal.h>
#endif

#ifdef CONFIG_XNUPOST
#include <tests/xnupost.h>
kern_return_t console_serial_test(void);
kern_return_t console_serial_parallel_log_tests(void);
#endif

/* Structure representing the console ring buffer. */
static struct {
	/* The ring buffer backing store. */
	char *buffer;

	/* The total length of the ring buffer. */
	int len;

	/**
	 * The number of characters that have been written into the buffer that need
	 * to be drained.
	 */
	int used;

	/**
	 * Number of reserved regions in the buffer. These are regions that are
	 * currently being written into by various CPUs. We use this as a way of
	 * determining when it's safe to drain the buffer.
	 */
	int nreserved;

	/* The location in the buffer thats written to next. */
	char *write_ptr;

	/* The location in the buffer that will be drained next. */
	char *read_ptr;

	/* Synchronizes the flushing of the ring buffer to hardware */
	lck_mtx_t flush_lock;

	/**
	 * Synchronizes reserving space in the ring buffer and ensures that only
	 * completed writes are flushed.
	 */
	lck_ticket_t write_lock;
} console_ring;

/**
 * We don't dedicate any buffer space to specific CPUs, but this value is used
 * to scale the size of the console buffer by the number of CPUs.
 *
 * How many bytes-per-cpu to allocate in the console ring buffer. Also affects
 * the maximum number of bytes a single console thread can drain.
 */
#define CPU_CONS_BUF_SIZE 256

/* Scale the size of the console ring buffer by the number of CPUs. */
#define KERN_CONSOLE_RING_SIZE vm_map_round_page(CPU_CONS_BUF_SIZE * (MAX_CPUS + 1), PAGE_SIZE - 1)

#define MAX_FLUSH_SIZE_LOCK_HELD 16
#define MAX_TOTAL_FLUSH_SIZE (MAX(2, MAX_CPUS) * CPU_CONS_BUF_SIZE)

extern int serial_getc(void);
extern void serial_putc_options(char, bool);

#if DEBUG || DEVELOPMENT
TUNABLE(bool, allow_printf_from_interrupts_disabled_context, "nointr_consio", false);
#else
#define allow_printf_from_interrupts_disabled_context false
#endif

SECURITY_READ_ONLY_EARLY(struct console_ops) cons_ops[] = {
	{
		.putc = serial_putc_options, .getc = _serial_getc,
	},
	{
		.putc = vcputc_options, .getc = _vcgetc,
	},
};

SECURITY_READ_ONLY_EARLY(uint32_t) nconsops = (sizeof cons_ops / sizeof cons_ops[0]);

#if __x86_64__
uint32_t cons_ops_index = VC_CONS_OPS;
#else
SECURITY_READ_ONLY_LATE(uint32_t) cons_ops_index = VC_CONS_OPS;
#endif

/* vc-text=1 (pe_init.c): also write each console character to the other console. */
extern bool console_mirror;
bool console_mirror = false;

LCK_GRP_DECLARE(console_lck_grp, "console");

/* If the NMI string is entered into the console, the system will enter the debugger. */
#define NMI_STRING_SIZE 32
char nmi_string[NMI_STRING_SIZE] = "afDIGHr84A84jh19Kphgp428DNPdnapq";
static int nmi_counter           = 0;

/**
 * This is used to prevent console output from going through the console ring
 * buffer synchronization in cases where that could cause issues (e.g., during
 * panics/stackshots and going down for sleep).
 */
static bool console_suspended = false;

/**
 * Controls console output for underlying serial or video console.
 * To be used only by core console and init accessors.
 */
int disableConsoleOutput;

/**
 * Enforce policies around when console I/O is allowed. Most importantly about
 * not performing console I/O while interrupts are disabled (which can cause
 * serious latency issues).
 *
 * @return True if console I/O should be allowed, false otherwise.
 */
static inline bool
console_io_allowed(void)
{
	if (!allow_printf_from_interrupts_disabled_context &&
	    !console_suspended &&
	    startup_phase >= STARTUP_SUB_EARLY_BOOT &&
	    !ml_get_interrupts_enabled()) {
#if defined(__arm64__) || DEBUG || DEVELOPMENT
		panic("Console I/O from interrupt-disabled context");
#else
		return false;
#endif
	}

	return true;
}

/**
 * Initialize the console ring buffer and console lock. It's still possible to
 * call console_write() before initializing the ring buffer. In that case the
 * data will get outputted directly to the underlying serial/video console
 * without synchronization.
 *
 * This function is also safe to call multiple times. Any call after the first
 * will return early without doing anything.
 */
void
console_init(void)
{
	if (console_ring.len != 0) {
		return;
	}

	kmem_alloc(kernel_map, (vm_offset_t *)&console_ring.buffer,
	    KERN_CONSOLE_RING_SIZE + ptoa(2), KMA_NOFAIL | KMA_PERMANENT |
	    KMA_KOBJECT | KMA_PERMANENT | KMA_GUARD_FIRST | KMA_GUARD_LAST |
	    KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_OSFMK);

	console_ring.buffer   += PAGE_SIZE; /* Skip past the first guard page. */
	console_ring.len       = KERN_CONSOLE_RING_SIZE;
	console_ring.used      = 0;
	console_ring.nreserved = 0;
	console_ring.read_ptr  = console_ring.buffer;
	console_ring.write_ptr = console_ring.buffer;

	lck_mtx_init(&console_ring.flush_lock, &console_lck_grp, LCK_ATTR_NULL);
	lck_ticket_init(&console_ring.write_lock, &console_lck_grp);
}

/**
 * Returns true when the console has already been initialized.
 */
static inline bool
is_console_initialized(void)
{
	return console_ring.len == KERN_CONSOLE_RING_SIZE;
}

/**
 * Return the index to the currently selected console (serial/video). This is
 * an index into the "cons_ops[]" array of function pointer structs.
 */
static inline uint32_t
get_cons_ops_index(void)
{
	uint32_t idx = cons_ops_index;

	if (idx >= nconsops) {
		panic("Bad cons_ops_index: %d", idx);
	}

	return idx;
}

#if __arm64__
/*
 * pong (UniXNU-pong pong-ramlog.patch): unattended boot debugging on the Nothing Phone (2), all off unless the
 * boot-args below are set.
 *
 * Console copies in RAM: every byte _cnputc sees (minus '\r'), plus pong's own notes.
 *  - pong-ramlog=0xa7605000: one Linux persistent_ram ring ("DBGC" header) in Nothing's 32 KiB bootloader-log
 *    buffer, which Qualcomm crash-dump mode exports as md_UEFI_LOG.
 *  - pong-ramoops=0x85200000: Android's ramoops console zone (+0) and pmsg zone (+2 MiB). Each zone gets a valid
 *    persistent_ram header (start 0, size = the whole data area), so Android's next boot shows the data areas as
 *    /sys/fs/pstore/console-ramoops-0 and pmsg-ramoops-0. Each data area holds PONG_RO_COPIES rings
 *    (32-byte header "PNG2", index, next, used and their complements; data XORed with pong_mask()),
 *    so DRAM decay across a cold reset is outvoted bit by bit on the Mac (tools/pong-xnu-log.py).
 * pong-dload-off=1: clear Qualcomm download mode at init (TCSR dload bits through the SCM IO calls, as Linux qcom_scm
 *    does at probe), so neither a reset nor a watchdog bite stops in crash-dump mode, whose minidumps are encrypted
 *    here (2026-12-20: a DBGC ring XNU wrote into md_UEFI_LOG came back as random bytes).
 * pong-wdt=<s>: arm Gunyah's watchdog for this VM (bark 30 s, bite 32 s: u16 milliseconds, Gunyah's limit). Pets: from
 *    console output (at most once a second) until the timer below runs, then from the timer, until <s> seconds
 *    after arming; at <s> the timer warm-resets. A bite therefore means timer interrupts stopped (a hard hang).
 * pong-quiet=<s>: once timers run (STARTUP EARLY_BOOT), warm-reset after <s> seconds without console output.
 * pong-panic-reset=<s>: after a panic, wait <s> seconds (screen readable), then warm-reset.
 * Warm reset = PSCI SYSTEM_RESET, then SYSTEM_RESET2 (warm): DRAM is kept, so the copies come back without decay
 *    (a crash-dump + Sahara hard reset flipped ~9% of the bits, mostly 1 -> 0). If both return, pets stop.
 */
#include <kern/misc_protos.h> /* snprintf */
#include <kern/timer_call.h>
#include <kern/clock.h>
#include <kern/simple_lock.h>

void pong_ramlog_init(void);
void pong_panic_reset(void);
/* bsd/kern/kern_exit.c (UniXNU-pong pong-bootcount.patch) */
void pong_count_console_line(const char *s, uint32_t len);
void pong_count_summary(void (*note)(const char *));
static bool pong_count_half_noted, pong_count_late_noted;
static char pong_count_line[160];
static uint32_t pong_count_line_len;

#define PONG_PRAM_SIG           0x43474244u     /* Linux PERSISTENT_RAM_SIG ("DBGC") */
#define PONG_RING_MAGIC         0x32474e50u     /* "PNG2": scrambled data, header with complements */
#define PONG_PRAM_HDR           12u             /* persistent_ram header: sig, start, size */
#define PONG_RING_HDR           32u             /* magic, index, next, used, then their complements */
#define PONG_MD_PADDR           0xa7605000ULL   /* md_UEFI_LOG */
#define PONG_MD_SIZE            0x8000u
#define PONG_RO_PADDR           0x85200000ULL   /* Android ramoops (Nothing's cape-alk overlay): console, then pmsg */
#define PONG_RO_ZONE            0x200000u
#define PONG_RO_ZONES           2u
#define PONG_RO_COPIES          8u
#define PONG_GH_WDT_CONTROL     0x86000005ULL
#define PONG_GH_WDT_PET         0x86000007ULL
#define PONG_GH_WDT_SET_TIME    0x86000008ULL
#define PONG_PSCI_FEATURES      0x8400000aULL
#define PONG_PSCI_SYSTEM_RESET  0x84000009ULL
#define PONG_PSCI_SYSTEM_RESET2 0xc4000012ULL
#define PONG_SCM_IO_READ        0xc2000501ULL   /* SIP fast SMC64, svc 5 (IO), cmd 1 */
#define PONG_SCM_IO_WRITE       0xc2000502ULL
#define PONG_TCSR_DLOAD         0x1fd3000ULL    /* sm8450: qcom,dload-mode = <&tcsr 0x13000> */
#define PONG_DLOAD_MASK         0x30u

static volatile uint32_t *pong_md_hdr;
static volatile uint8_t *pong_md_data;
static uint32_t pong_md_cap, pong_md_next, pong_md_used;
static volatile uint8_t *pong_ro_ring[PONG_RO_ZONES * PONG_RO_COPIES];
static uint32_t pong_ro_rings, pong_ro_cap, pong_ro_next, pong_ro_used;
static uint64_t pong_freq, pong_wdt_armed, pong_wdt_span, pong_wdt_last;
static bool pong_wdt_on, pong_wdt_noted, pong_panic_reset_ran, pong_dload_cleared, pong_pet_error;
static uint64_t pong_last_out, pong_quiet;
/* pong-systrace=<max pid>: BSD syscalls and Mach traps of pids 1..max into the RAM copies only (not the console), on
 * entry (">") and return ("<"), at most pong-systrace-lines lines (default 50000; the rings keep the newest).
 * Hooks in bsd/dev/arm/systemcalls.c and osfmk/arm64/bsd_arm64.c (UniXNU-pong pong-systrace.patch). */
extern uint32_t pong_systrace_max;
uint32_t pong_systrace_max;
static uint32_t pong_systrace_left;
static timer_call_data_t pong_tick_call;

static inline uint64_t
pong_cnt(void)
{
	__builtin_arm_isb(0xf);
	return __builtin_arm_rsr64("CNTVCT_EL0");
}

static uint64_t
pong_smc(uint64_t fid, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t *r1)
{
	const bool scm = fid == PONG_SCM_IO_READ || fid == PONG_SCM_IO_WRITE;
	uint64_t op = fid, session = 0;

	for (unsigned int attempt = 0;; attempt++) {
		register uint64_t x0 __asm__("x0") = op;
		register uint64_t x1 __asm__("x1") = a1;
		register uint64_t x2 __asm__("x2") = a2;
		register uint64_t x3 __asm__("x3") = a3;
		register uint64_t x4 __asm__("x4") = 0;
		register uint64_t x5 __asm__("x5") = 0;
		register uint64_t x6 __asm__("x6") = session;
		register uint64_t x7 __asm__("x7") = 0;
		__asm__ volatile ("smc #0"
		    : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
		    :
		    : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
		if (!scm || x0 != 1 || attempt == 16) {
			if (r1 != NULL) {
				*r1 = x1;
			}
			return x0;
		}
		/* QCOM_SCM_INTERRUPTED: resume (x0 = 1) with the original arguments and the returned session (x6). */
		op = 1;
		session = x6;
	}
}

/* Map [paddr, paddr + size) as device memory (16 KiB pages: map the enclosing pages) and evict any line a
 * cacheable alias (UEFI's write-back mapping of its log buffer) may still hold over it. */
static volatile uint8_t *
pong_map(uint64_t paddr, uint32_t size)
{
	uint64_t base = trunc_page_64(paddr);
	uint64_t end = round_page_64(paddr + size);
	vm_offset_t va = ml_io_map((vm_offset_t)base, (vm_size_t)(end - base));
	if (va == 0) {
		return NULL;
	}
	volatile uint8_t *p = (volatile uint8_t *)(va + (paddr - base));
	for (uint32_t off = 0; off < size; off += 64) {
		__asm__ volatile ("dc civac, %0" : : "r"(p + off) : "memory");
	}
	__builtin_arm_dsb(0xf);
	return p;
}

/* Per ring and offset XOR mask. A cold reset flips ~18% of the 1 bits to 0 (0 -> 1 ~0.5%), and identical copies
 * decay alike (data-dependent retention), so each ring stores the text under its own mask: every bit is then a 0 in
 * about half of the rings, and the patterns differ. tools/pong-xnu-log.py computes the same mask. */
static inline uint8_t
pong_mask(uint32_t ring, uint32_t at)
{
	uint32_t h = at * 0x9e3779b1u + ring * 0x7f4a7c15u + 0x6a09e667u;
	h ^= h >> 16;
	h *= 0x85ebca6bu;
	h ^= h >> 13;
	h *= 0xc2b2ae35u;
	h ^= h >> 16;
	return (uint8_t)h;
}

static inline void
pong_ring_hdr(volatile uint32_t *rh, uint32_t next, uint32_t used)
{
	rh[2] = next;
	rh[3] = used;
	rh[6] = ~next;
	rh[7] = ~used;
}

/* Shared by console drains, unbuffered output, timer notes and panic.
 * A debugger can stop the owner. Never sleep, wait indefinitely or steal
 * its lock. Keep SMC, formatting and the USB bulk copy outside the lock. */
static hw_lock_data_t pong_log_lock;
static bool pong_log_ready;
static uint32_t pong_log_drops;
static uint64_t pong_log_bytes; /* normal memory only, counts full laps */

static bool
pong_log_try(boolean_t *saved, unsigned tries)
{
	*saved = ml_set_interrupts_enabled(FALSE);
	for (unsigned i = 0; i < tries; i++) {
		if (hw_lock_try(&pong_log_lock, &console_lck_grp)) {
			__builtin_arm_dmb(0xf); /* include the Device mapping */
			return true;
		}
		__asm__ volatile ("yield");
	}
	(void)ml_set_interrupts_enabled(*saved);
	return false;
}

static void
pong_log_end(boolean_t saved)
{
	__builtin_arm_dmb(0xf);
	hw_lock_unlock(&pong_log_lock);
	(void)ml_set_interrupts_enabled(saved);
}

uint32_t pong_ramlog_drops(void);
uint32_t
pong_ramlog_drops(void)
{
	return __atomic_load_n(&pong_log_drops, __ATOMIC_RELAXED);
}

/* The USB console worker sleeps while there is nothing to send. Before it looks at the log for the last time it asks for one call
 * (pong_ramlog_want), so writers wake it once per sleep, not once per line. The log's lock orders the two: a writer that had it before
 * the worker has written what the worker reads, one that gets it later sees the wish.
 * Only from where a thread may be woken. What is written with a spin lock held, in an interrupt or in a panic is fetched when the worker
 * looks by itself, 50 ms later at most. So is the output of the run command (pong_run_record, which belongs to pong-smp4.patch). */
static void (*pong_log_bell)(void);
static uint32_t pong_log_wanted;
void pong_ramlog_listen(void (*bell)(void));
void
pong_ramlog_listen(void (*bell)(void))
{
	__atomic_store_n(&pong_log_bell, bell, __ATOMIC_RELEASE);
}
void pong_ramlog_want(void);
void
pong_ramlog_want(void)
{
	__atomic_store_n(&pong_log_wanted, 1u, __ATOMIC_SEQ_CST);
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
}
static void
pong_log_knock(void)
{
	if (!__atomic_load_n(&pong_log_wanted, __ATOMIC_RELAXED) || get_preemption_level() != 0 || !ml_get_interrupts_enabled() ||
	    kernel_debugger_entry_count || pong_panic_reset_ran) {
		return;
	}
	void (*bell)(void) = __atomic_load_n(&pong_log_bell, __ATOMIC_ACQUIRE);
	if (bell != NULL && __atomic_exchange_n(&pong_log_wanted, 0u, __ATOMIC_SEQ_CST)) {
		bell();
	}
}

static bool
pong_log_identity(volatile const uint32_t *h, uint32_t i)
{
	return h[0] == PONG_RING_MAGIC && h[1] == i &&
	       h[4] == ~PONG_RING_MAGIC && h[5] == ~i;
}

/* Read twice under the writer lock. Never derive an address from DRAM.
 * The only mappings returned are the permanent, boot-initialized copies
 * in the console zone. A torn cursor may select another copy, a foreign
 * DBGC or primary PNG2 identity vetoes all of them. */
static bool
pong_log_matches(volatile const uint32_t *h, uint32_t i)
{
	return pong_log_identity(h, i) && h[2] == pong_ro_next &&
	       h[3] == pong_ro_used && h[6] == ~pong_ro_next && h[7] == ~pong_ro_used;
}

/* 1 valid, 0 busy or inconsistent, -1 absent or foreign primary. */
int pong_ramlog_snapshot(uint32_t, uint32_t, volatile const uint8_t **, uint64_t *);
int
pong_ramlog_snapshot(uint32_t i, uint32_t cap, volatile const uint8_t **data, uint64_t *written)
{
	boolean_t saved;
	if (!__atomic_load_n(&pong_log_ready, __ATOMIC_ACQUIRE) ||
	    pong_ro_rings != PONG_RO_ZONES * PONG_RO_COPIES || !cap || cap != pong_ro_cap ||
	    i >= PONG_RO_COPIES || !pong_ro_ring[0] || !pong_ro_ring[i]) {
		return -1;
	}
	if (!pong_log_try(&saved, 8)) {
		return 0;
	}
	volatile const uint32_t *zone = (volatile const uint32_t *)(uintptr_t)(pong_ro_ring[0] - PONG_PRAM_HDR);
	volatile const uint32_t *primary = (volatile const uint32_t *)(uintptr_t)pong_ro_ring[0];
	volatile const uint32_t *h = (volatile const uint32_t *)(uintptr_t)pong_ro_ring[i];
	int result = 0;
	if (zone[0] != PONG_PRAM_SIG || zone[1] != 0 || zone[2] != PONG_RO_ZONE - PONG_PRAM_HDR ||
	    !pong_log_identity(primary, 0)) {
		result = -1;
	} else if (pong_ro_next == pong_log_bytes % cap &&
	    pong_ro_used == (pong_log_bytes < cap ? (uint32_t)pong_log_bytes : cap) &&
	    pong_log_matches(h, i)) {
		__builtin_arm_dmb(0xf);
		if (pong_log_matches(h, i)) {
			*data = pong_ro_ring[i] + PONG_RING_HDR;
			*written = pong_log_bytes;
			result = 1;
		}
	}
	pong_log_end(saved);
	return result;
}

static void
pong_log_byte_locked(char c, bool publish)
{
	if (c == '\r') {
		return;
	}
	if (pong_md_hdr != NULL) {
		pong_md_data[pong_md_next] = (uint8_t)c;
		pong_md_next = (pong_md_next + 1 == pong_md_cap) ? 0 : pong_md_next + 1;
		if (pong_md_used < pong_md_cap) {
			pong_md_used++;
		}
		if (publish) {
			pong_md_hdr[1] = pong_md_next;
			pong_md_hdr[2] = pong_md_used;
		}
	}
	if (pong_ro_rings != 0) {
		pong_log_bytes++;
		uint32_t at = pong_ro_next;
		pong_ro_next = (at + 1 == pong_ro_cap) ? 0 : at + 1;
		if (pong_ro_used < pong_ro_cap) {
			pong_ro_used++;
		}
		for (uint32_t i = 0; i < pong_ro_rings; i++) {
			volatile uint8_t *r = pong_ro_ring[i];
			r[PONG_RING_HDR + at] = (uint8_t)c ^ pong_mask(i, at);
			if (publish) {
				pong_ring_hdr((volatile uint32_t *)(uintptr_t)r, pong_ro_next, pong_ro_used);
			}
		}
	}
}

// Serialize the bounded frame *before* tty chunking. Publish the cursor
// only on its terminating LF. The device mappings already exist, and no
// user access, printf, allocation, wait or SMC occurs under the spin lock.
bool pong_run_record(const char *, size_t);
bool
pong_run_record(const char *line, size_t len)
{
	boolean_t saved;
	if (!len || len > 960 || line[len - 1] != '\n' ||
	    !__atomic_load_n(&pong_log_ready, __ATOMIC_ACQUIRE) || !pong_ro_rings ||
	    console_suspended || pong_panic_reset_ran || !is_console_initialized()) {
		return false;
	}
	lck_mtx_lock(&console_ring.flush_lock);
	if (!pong_log_try(&saved, 128)) {
		lck_mtx_unlock(&console_ring.flush_lock);
		return false;
	}
	if (line[0] != '\n') {
		pong_log_byte_locked('\n', false);
	}
	for (size_t i = 0; i < len; i++) {
		pong_log_byte_locked(line[i], i + 1 == len);
	}
	__atomic_store_n(&pong_last_out, pong_cnt(), __ATOMIC_RELAXED);
	pong_log_end(saved);
	lck_mtx_unlock(&console_ring.flush_lock);
	return true;
}

static bool
pong_raw_putc(char c, bool console)
{
	boolean_t saved;
	if (!__atomic_load_n(&pong_log_ready, __ATOMIC_ACQUIRE)) {
		return false;
	}
	if (!pong_log_try(&saved, kernel_debugger_entry_count || pong_panic_reset_ran ? 4 : 128)) {
		(void)__atomic_fetch_add(&pong_log_drops, 1u, __ATOMIC_RELAXED);
		return false;
	}
	pong_log_byte_locked(c, true);
	if (console) {
		/* Console lines, for the bounded first/last line records of pong-bootcount.patch. */
		const uint32_t pos = __atomic_load_n(&pong_count_line_len, __ATOMIC_RELAXED);
		if (c == '\n') {
			pong_count_console_line(pong_count_line, pos);
			__atomic_store_n(&pong_count_line_len, 0u, __ATOMIC_RELAXED);
		} else if (pos < sizeof(pong_count_line)) {
			pong_count_line[pos] = c;
			__atomic_store_n(&pong_count_line_len, pos + 1u, __ATOMIC_RELAXED);
		}
		__atomic_store_n(&pong_last_out, pong_cnt(), __ATOMIC_RELAXED);
	}
	pong_log_end(saved);
	return true;
}

/* pong's own lines: into the RAM copies only (not through the console, so safe from any context). */
/* noinline: clang otherwise unrolls short constant notes into immediates (bigger code, strings gone). */
__attribute__((noinline)) static void
pong_note(const char *s)
{
	while (*s != '\0') {
		(void)pong_raw_putc(*s++, false);
	}
}

/* Thread-only SMP reports go to the same serialized console mirror as the
 * graphics console. Do not count the reporter as user-visible boot progress
 * for pong-quiet or pet the watchdog from it. Never call from an IRQ. */
void pong_smp_line(const char *line);
void
pong_smp_line(const char *line)
{
	if (!is_console_initialized() || console_suspended || pong_panic_reset_ran) {
		return;
	}
	lck_mtx_lock(&console_ring.flush_lock);
	pong_note(line);
	lck_mtx_unlock(&console_ring.flush_lock);
	pong_log_knock();
}

/* Only a received command can grant time. Petting, TX, automatic
 * replays, enumeration and userspace polls cannot extend the deadline. */
/* One outstanding event per core. No printing, lock acquisition, extra
 * stack walk or Device access on the preemption measurement path. */
struct pong_latency {
	uint32_t state;
	unsigned mode;
	uint64_t start, end, net, threshold;
	uintptr_t bt[3], finish;
};
static struct pong_latency pong_slow[8];
static uint32_t pong_slow_count;
void pong_latency_save(unsigned, unsigned, uint64_t, uint64_t, uint64_t, uint64_t, const uintptr_t *, uintptr_t);
__attribute__((noinline)) void
pong_latency_save(unsigned cpu, unsigned mode, uint64_t start, uint64_t end,
    uint64_t net, uint64_t threshold, const uintptr_t *bt, uintptr_t finish)
{
	if (cpu >= 8) {
		return;
	}
	(void)__atomic_add_fetch(&pong_slow_count, 1u, __ATOMIC_RELAXED);
	struct pong_latency *slot = &pong_slow[cpu];
	uint32_t empty = 0;
	if (!__atomic_compare_exchange_n(&slot->state, &empty, 1u, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
		return;
	}
	slot->mode = mode;
	slot->start = start;
	slot->end = end;
	slot->net = net;
	slot->threshold = threshold;
	for (unsigned i = 0; i < 3; ++i) {
		slot->bt[i] = bt[i];
	}
	slot->finish = finish;
	__atomic_store_n(&slot->state, 2u, __ATOMIC_RELEASE);
}

/* Single reader on the existing SMP reporting thread. Keep line writes
 * serialized with the live reader and release the mutex between lines.
 * Deadline/reset decisions, USB expiry and Gunyah pets stay on the timer. */
static uint32_t pong_report_pending;
static uint32_t pong_pet_failures;
static uint64_t pong_tick_previous, pong_tick_largest;
void pong_report_work(void);
__attribute__((noinline)) void
pong_report_work(void)
{
	char line[320];
	if (pong_panic_reset_ran || console_suspended || !is_console_initialized()) {
		return;
	}
	for (unsigned cpu = 0; cpu < 8; ++cpu) {
		struct pong_latency *s = &pong_slow[cpu];
		if (__atomic_load_n(&s->state, __ATOMIC_ACQUIRE) != 2) {
			continue;
		}
		snprintf(line, sizeof(line), "\npong-slow: cpu=%u mode=%u total=%u start=%llu end=%llu net=%llu limit=%llu bt=%lx/%lx/%lx finish=%lx\n",
		    cpu, s->mode, __atomic_load_n(&pong_slow_count, __ATOMIC_RELAXED), s->start, s->end,
		    s->net, s->threshold, s->bt[0], s->bt[1], s->bt[2], s->finish);
		__atomic_store_n(&s->state, 0u, __ATOMIC_RELEASE);
		pong_smp_line(line);
	}
	unsigned flags = __atomic_exchange_n(&pong_report_pending, 0u, __ATOMIC_ACQUIRE);
	if (flags) {
		uint64_t begin = pong_cnt();
		pong_smp_line(flags & 2 ? "\npong: 10 s before the pong-wdt deadline: boot counters\n" :
		    "\npong: half the pong-wdt span: boot counters so far\n");
		pong_count_summary(pong_smp_line);
		snprintf(line, sizeof(line), "pong-report: thread flags=%u ticks=%llu maxTickGap=%llu failedPets=%u slow=%u\n",
		    flags, pong_cnt() - begin, __atomic_load_n(&pong_tick_largest, __ATOMIC_RELAXED),
		    __atomic_load_n(&pong_pet_failures, __ATOMIC_RELAXED), __atomic_load_n(&pong_slow_count, __ATOMIC_RELAXED));
		pong_smp_line(line);
	}
}

static uint64_t pong_usb_until;
static uint32_t pong_usb_reset_pending;
void pong_usb_dump_done(unsigned mode);
bool pong_usb_active(void);
void pong_usb_contact(bool present);

void
pong_usb_dump_done(unsigned mode)
{
	__atomic_store_n(&pong_usb_reset_pending, mode, __ATOMIC_RELEASE);
}

bool
pong_usb_active(void)
{
	return pong_cnt() < __atomic_load_n(&pong_usb_until, __ATOMIC_ACQUIRE);
}

void
pong_usb_contact(bool present)
{
	uint64_t until = present ? pong_cnt() + 120 * pong_freq : 0;
	__atomic_store_n(&pong_usb_until, until, __ATOMIC_RELEASE);
}

static void
pong_wdt_pet(void)
{
	uint64_t now = pong_cnt();
	if (now - pong_wdt_last < pong_freq) {
		return;
	}
	if (now - pong_wdt_armed >= pong_wdt_span && !pong_usb_active()) {
		pong_wdt_on = false;
		if (!pong_wdt_noted) {
			pong_wdt_noted = true;
			pong_note("\npong: pong-wdt deadline: no more pets, bite in 32 s\n");
		}
		return;
	}
	pong_wdt_last = now;
	if ((uint32_t)pong_smc(PONG_GH_WDT_PET, 0, 0, 0, NULL) != 0 && !pong_pet_error) {
		pong_pet_error = true;
		pong_note("\npong: watchdog PET failed\n");
	}
}

static void
pong_dload_off(void)
{
	uint64_t r, val = 0;
	char line[160];

	if (pong_dload_cleared) {
		return;
	}
	pong_dload_cleared = true;
	r = pong_smc(PONG_SCM_IO_READ, 1, PONG_TCSR_DLOAD, 0, &val);
	snprintf(line, sizeof(line), "pong: TCSR dload read %#llx value %#llx\n", r, val);
	pong_note(line);
	if (r == 0 && ((uint32_t)val & PONG_DLOAD_MASK) != 0) {
		r = pong_smc(PONG_SCM_IO_WRITE, 2, PONG_TCSR_DLOAD, (uint32_t)val & ~PONG_DLOAD_MASK, NULL);
		snprintf(line, sizeof(line), "pong: TCSR dload write %#llx\n", r);
		pong_note(line);
		if (r == 0) {
			r = pong_smc(PONG_SCM_IO_READ, 1, PONG_TCSR_DLOAD, 0, &val);
			snprintf(line, sizeof(line), "pong: TCSR dload readback %#llx value %#llx\n", r, val);
			pong_note(line);
		}
	}
}

static void
pong_warm_reset(const char *why)
{
	uint64_t r;
	char line[200];

	snprintf(line, sizeof(line), "\npong: %s: reset\n", why);
	pong_note(line);
	/* Reset cannot wait for a report or spend tens of ms in an IRQ. */
	r = pong_smc(PONG_PSCI_FEATURES, PONG_PSCI_SYSTEM_RESET2, 0, 0, NULL);
	if ((int32_t)r >= 0) {
		pong_note("pong: PSCI SYSTEM_RESET2 warm\n");
		__builtin_arm_dsb(0xf);
		r = pong_smc(PONG_PSCI_SYSTEM_RESET2, 0, 0, 0, NULL);
		snprintf(line, sizeof(line), "pong: SYSTEM_RESET2 returned %#llx\n", r);
	} else {
		snprintf(line, sizeof(line), "pong: PSCI_FEATURES(SYSTEM_RESET2) %#llx: not supported\n", r);
	}
	pong_note(line);
	pong_note("pong: PSCI SYSTEM_RESET\n");
	__builtin_arm_dsb(0xf);
	r = pong_smc(PONG_PSCI_SYSTEM_RESET, 0, 0, 0, NULL);
	snprintf(line, sizeof(line), "pong: SYSTEM_RESET returned %#llx; pets stop, the watchdog bites\n", r);
	pong_note(line);
	pong_wdt_on = false;
	pong_quiet = 0;
}

/* One panic record, emitted by the debugger before reboot. Never acquire
 * the console lock here. A stopped CPU can own it. Do not touch a ring
 * header or anything outside the already mapped Android zones.
 * Disjoint offsets across the eight mirrors keep seven ordinary copies
 * of every tail byte available even where a capsule covers one copy. */
struct pong_capsule {
	uint32_t magic, cpu;
	uint64_t caller, tick, armed;
	uint32_t len;
	char text[344];
	uint32_t crc;
};
_Static_assert(sizeof(struct pong_capsule) == 384, "PNC4 layout");
_Static_assert(64 + 15 * 983 + 384 <= 16384, "PNC4 slice");
static struct pong_capsule pong_pnc;
static inline volatile uint8_t *
pong_pnc_slot(unsigned i, unsigned k)
{
	return pong_ro_ring[i] + PONG_RING_HDR + (i % 8) * 16384 + 64 + k * 983;
}

void pong_panic_record(unsigned, uint64_t, const char *, unsigned);
__attribute__((noinline)) void
pong_panic_record(unsigned cpu, uint64_t caller, const char *s, unsigned n)
{
	if (!__atomic_load_n(&pong_log_ready, __ATOMIC_ACQUIRE) ||
	    pong_ro_rings != 16 || pong_ro_cap != 262096 || cpu >= 8) {
		return;
	}
	struct pong_capsule *c = &pong_pnc;
	c->magic = 0x34434e50; /* PNC4 */
	c->cpu = cpu;
	c->caller = caller;
	c->tick = pong_cnt();
	c->armed = pong_wdt_armed;
	c->len = n < sizeof(c->text) ? n : (unsigned)sizeof(c->text);
	for (unsigned j = 0; j < c->len; ++j) {
		c->text[j] = s[j];
	}
	const uint8_t *p = (const uint8_t *)c;
	uint32_t crc = ~0u;
	for (unsigned j = 0; j < sizeof(*c) - 4; ++j) {
		crc ^= p[j];
		for (unsigned b = 0; b < 8; ++b) {
			crc = (crc >> 1) ^ ((0u - (crc & 1)) & 0xedb88320u);
		}
	}
	c->crc = ~crc;
	for (unsigned k = 0; k < 16; ++k) {
		for (unsigned i = 0; i < 16; ++i) {
			volatile uint8_t *dst = pong_pnc_slot(i, k);
			for (unsigned j = 0; j < sizeof(*c); ++j) {
				dst[j] = p[j] ^ pong_mask(64 + i * 16 + k, j);
			}
		}
		__builtin_arm_dsb(0xf);
	}
}

void
pong_ramlog_init(void)
{
	uint64_t paddr = 0, wdt = 0, r_set = ~0ULL, r_on = ~0ULL;
	char line[200];

	hw_lock_init(&pong_log_lock);
	pong_freq = __builtin_arm_rsr64("CNTFRQ_EL0");
	if (PE_parse_boot_argn("pong-wdt", &wdt, sizeof(wdt)) && wdt != 0 && pong_freq != 0) {
		r_set = (uint32_t)pong_smc(PONG_GH_WDT_SET_TIME, 30000, 32000, 0, NULL);
		r_on = (r_set == 0) ? (uint32_t)pong_smc(PONG_GH_WDT_CONTROL, 3, 0, 0, NULL) : ~0ULL;
		if (r_set == 0 && r_on == 0) {
			pong_wdt_armed = pong_wdt_last = pong_cnt();
			pong_wdt_span = wdt * pong_freq;
			pong_wdt_on = true;
		}
	}
	if (PE_parse_boot_argn("pong-ramlog", &paddr, sizeof(paddr)) && paddr == PONG_MD_PADDR) {
		volatile uint8_t *p = pong_map(PONG_MD_PADDR, PONG_MD_SIZE);
		if (p != NULL) {
			volatile uint32_t *h = (volatile uint32_t *)(uintptr_t)p;
			pong_md_data = p + PONG_PRAM_HDR;
			pong_md_cap = PONG_MD_SIZE - PONG_PRAM_HDR;
			h[1] = 0;
			h[2] = 0;
			h[0] = PONG_PRAM_SIG;
			pong_md_hdr = h;
		}
	}
	paddr = 0;
	if (PE_parse_boot_argn("pong-ramoops", &paddr, sizeof(paddr)) && paddr == PONG_RO_PADDR) {
		volatile uint8_t *p = pong_map(PONG_RO_PADDR, PONG_RO_ZONE * PONG_RO_ZONES);
		if (p != NULL) {
			const uint32_t area = PONG_RO_ZONE - PONG_PRAM_HDR;            /* persistent_ram data area */
			const uint32_t copy = (area / PONG_RO_COPIES) & ~15u;          /* one ring with its header */
			pong_ro_cap = copy - PONG_RING_HDR;
			for (uint32_t z = 0; z < PONG_RO_ZONES; z++) {
				volatile uint8_t *zone = p + z * PONG_RO_ZONE;
				for (uint32_t c = 0; c < PONG_RO_COPIES; c++) {
					volatile uint32_t *rh = (volatile uint32_t *)(uintptr_t)(zone + PONG_PRAM_HDR + c * copy);
					rh[0] = PONG_RING_MAGIC;
					rh[1] = z * PONG_RO_COPIES + c;
					rh[4] = ~PONG_RING_MAGIC;
					rh[5] = ~(z * PONG_RO_COPIES + c);
					pong_ring_hdr(rh, 0, 0);
				}
				volatile uint32_t *ph = (volatile uint32_t *)(uintptr_t)zone;
				ph[1] = 0;
				ph[2] = area;
				ph[0] = PONG_PRAM_SIG;
			}
			for (uint32_t z = 0; z < PONG_RO_ZONES; z++) {
				for (uint32_t c = 0; c < PONG_RO_COPIES; c++) {
					pong_ro_ring[pong_ro_rings++] = p + z * PONG_RO_ZONE + PONG_PRAM_HDR + c * copy;
				}
			}
		}
	}
	/* Invalidate any prior panic before publishing the map. */
	if (pong_ro_rings == 16 && pong_ro_cap == 262096) {
		for (unsigned i = 0; i < 16; i++) {
			for (unsigned k = 0; k < 16; k++) {
				volatile uint8_t *p = pong_pnc_slot(i, k);
				for (unsigned j = 0; j < 4; ++j) {
					p[j] = pong_mask(64 + i * 16 + k, j);
				}
			}
		}
	}
	extern unsigned pong_vsync_enabled, pong_metal_observe;
	unsigned clock = 1, metal = 1;
	if (PE_parse_boot_argn("pong-vsync", &clock, sizeof(clock)) && !clock) {
		pong_vsync_enabled = 0;
	}
	if (PE_parse_boot_argn("pong-metal", &metal, sizeof(metal)) && !metal) {
		pong_metal_observe = 0;
	}
	/* Single boot CPU. No byte writer or USB reader can see a partial map. */
	__builtin_arm_dmb(0xf);
	__atomic_store_n(&pong_log_ready, true, __ATOMIC_RELEASE);
	snprintf(line, sizeof(line), "pong: ramlog md_UEFI_LOG %s, ramoops %u rings of %u bytes; counter %llu at %llu Hz\n",
	    pong_md_hdr != NULL ? "on" : "off", pong_ro_rings, pong_ro_cap, pong_cnt(), pong_freq);
	pong_note(line);
	if (wdt != 0) {
		snprintf(line, sizeof(line), "pong: Gunyah watchdog bark 30 s bite 32 s: set_time %#llx control %#llx; pets for %llu s\n",
		    r_set, r_on, pong_wdt_on ? wdt : 0);
		pong_note(line);
	}
	uint64_t dload = 0, quiet = 0;
	if (PE_parse_boot_argn("pong-dload-off", &dload, sizeof(dload)) && dload != 0) {
		pong_dload_off();
	}
	if (PE_parse_boot_argn("pong-quiet", &quiet, sizeof(quiet)) && quiet != 0 && pong_freq != 0) {
		pong_quiet = quiet * pong_freq;
	}
	uint64_t st = 0, st_lines = 50000;
	if (PE_parse_boot_argn("pong-systrace", &st, sizeof(st)) && st != 0 && pong_ro_rings != 0) {
		(void)PE_parse_boot_argn("pong-systrace-lines", &st_lines, sizeof(st_lines));
		pong_systrace_left = (uint32_t)st_lines;
		pong_systrace_max = (uint32_t)st;
		snprintf(line, sizeof(line), "pong: systrace for pids 1..%llu, %llu lines\n", st, st_lines);
		pong_note(line);
	}
	__atomic_store_n(&pong_last_out, pong_cnt(), __ATOMIC_RELAXED);
}

/* 1 s timer from EARLY_BOOT on: pets, the pong-quiet and pong-wdt deadlines. Runs at interrupt level. */
static void
pong_tick(__unused timer_call_param_t p0, __unused timer_call_param_t p1)
{
	uint64_t now = pong_cnt();
	uint64_t interval = 0;

	uint64_t previous = pong_tick_previous;
	pong_tick_previous = now;
	if (previous && now >= previous && now - previous > __atomic_load_n(&pong_tick_largest, __ATOMIC_RELAXED)) {
		__atomic_store_n(&pong_tick_largest, now - previous, __ATOMIC_RELAXED);
	}
	bool held = pong_usb_active();
	if (pong_wdt_on && (held || now - pong_wdt_armed < pong_wdt_span)) {
		pong_wdt_last = now;
		if ((uint32_t)pong_smc(PONG_GH_WDT_PET, 0, 0, 0, NULL)) {
			(void)__atomic_add_fetch(&pong_pet_failures, 1u, __ATOMIC_RELAXED);
		}
	}
	uint32_t usb_mode = __atomic_exchange_n(&pong_usb_reset_pending, 0u, __ATOMIC_ACQUIRE);
	if (!pong_panic_reset_ran && (usb_mode == 1 || usb_mode == 2)) {
		pong_warm_reset(usb_mode == 2 ? "USB mode 2 no attach" : "USB 1b+ replay complete");
		return;
	}
	/* Do not consume the pending probe reset during a live session. */
	extern bool pong_take_reset_request(void);
	/* pong-health always asks for a reset after its probes. A desktop image arms pong-wdt for a year: stay up there. */
	if (!pong_panic_reset_ran && !held && pong_wdt_span < 86400 * pong_freq && pong_take_reset_request()) {
		pong_warm_reset("pong-health probe complete");
		return; /* PSCI returned: pong_warm_reset has stopped pets. */
	}
	/* Boot counters at half the span and 10 s before its end, from the timer (a console pet can end pets first). */
	if (!pong_panic_reset_ran && pong_wdt_on && !pong_count_half_noted && now - pong_wdt_armed >= pong_wdt_span / 2) {
		pong_count_half_noted = true;
		(void)__atomic_fetch_or(&pong_report_pending, 1u, __ATOMIC_RELEASE);
	} else if (!pong_panic_reset_ran && pong_wdt_on && !pong_count_late_noted && pong_wdt_span > 20 * pong_freq &&
	    now - pong_wdt_armed >= pong_wdt_span - 10 * pong_freq) {
		pong_count_late_noted = true;
		(void)__atomic_fetch_or(&pong_report_pending, 2u, __ATOMIC_RELEASE);
	}
	/* A concurrent console drain may publish a newer timestamp after
	 * pong_tick sampled now. Do not interpret that as unsigned wrap. */
	const uint64_t last_out = __atomic_load_n(&pong_last_out, __ATOMIC_RELAXED);
	if (!held && pong_quiet != 0 && now >= last_out && now - last_out >= pong_quiet) {
		pong_warm_reset("no console output for pong-quiet seconds");
	} else if (!held && pong_wdt_on && now - pong_wdt_armed >= pong_wdt_span) {
		pong_warm_reset("pong-wdt deadline");
	}
	nanoseconds_to_absolutetime(NSEC_PER_SEC, &interval);
	timer_call_enter(&pong_tick_call, mach_absolute_time() + interval, TIMER_CALL_SYS_CRITICAL | TIMER_CALL_LOCAL);
}

static void
pong_tick_start(void)
{
	uint64_t interval = 0;

	if (!pong_wdt_on && pong_quiet == 0) {
		return;
	}
	timer_call_setup(&pong_tick_call, pong_tick, NULL);
	nanoseconds_to_absolutetime(NSEC_PER_SEC, &interval);
	timer_call_enter(&pong_tick_call, mach_absolute_time() + interval, TIMER_CALL_SYS_CRITICAL | TIMER_CALL_LOCAL);
	pong_note("pong: 1 s timer running (pets, pong-quiet, pong-wdt deadline)\n");
}
STARTUP(EARLY_BOOT, STARTUP_RANK_LAST, pong_tick_start);

void
pong_panic_reset(void)
{
	uint64_t delay = 0;
	char line[160];

	if (pong_panic_reset_ran || !PE_parse_boot_argn("pong-panic-reset", &delay, sizeof(delay)) || pong_freq == 0) {
		return;
	}
	pong_panic_reset_ran = true; /* once: a nested panic spins */
	pong_quiet = 0;              /* the panic path owns the reset now */
	snprintf(line, sizeof(line), "\npong: panic: warm reset in %llu s\n", delay);
	pong_note(line);
	for (uint64_t until = pong_cnt() + delay * pong_freq; pong_cnt() < until;) {
		;
	}
	pong_warm_reset("panic");
}

void pong_systrace_log(int pid, int code, int phase, const char *name, uint64_t a0, uint64_t a1, uint64_t a2,
    uint64_t ret, const char *path);

/* One trace line: "sc <ms> <pid> ><code> name(a0, a1, a2) path" or "sc <ms> <pid> <<code> name err <a0> rv <ret>".
 * BSD syscalls have code >= 0, Mach traps the negative trap number. Interrupts off around the ring write (cpus=1). */
void
pong_systrace_log(int pid, int code, int phase, const char *name, uint64_t a0, uint64_t a1, uint64_t a2,
    uint64_t ret, const char *path)
{
	char line[224];
	uint64_t ms = (pong_freq >= 1000) ? pong_cnt() / (pong_freq / 1000) : 0;
	boolean_t istate;

	if (pong_systrace_left == 0) {
		return;
	}
	if (phase == '>') {
		snprintf(line, sizeof(line), "sc %llu %d >%d %s(%#llx, %#llx, %#llx)%s%s\n", ms, pid, code, name != NULL ? name : "",
		    a0, a1, a2, (path != NULL && path[0] != '\0') ? " " : "", path != NULL ? path : "");
	} else {
		snprintf(line, sizeof(line), "sc %llu %d <%d %s err %llu rv %#llx\n", ms, pid, code, name != NULL ? name : "", a0, ret);
	}
	istate = ml_set_interrupts_enabled(FALSE);
	if (pong_systrace_left != 0) {
		pong_systrace_left--;
		pong_note(line);
		if (pong_systrace_left == 0) {
			pong_note("sc: pong-systrace line budget used up\n");
		}
	}
	(void)ml_set_interrupts_enabled(istate);
}

static inline void
pong_ramlog_putc(char c)
{
	if (!pong_raw_putc(c, true)) {
		return;
	}
	if (pong_wdt_on) {
		pong_wdt_pet();
	}
}
#else /* !__arm64__ */
static inline void
pong_ramlog_putc(__unused char c)
{
}
#endif /* __arm64__ */

/*
 * pong: a graphics console (vc-text=0, or a display driver pausing the text console) sets disableConsoleOutput, and the
 * console sinks then drop every character before _cnputc. The RAM log, its console-line records and its quiet-timer and
 * watchdog pets must still see each character exactly once: _cnputs and console_write_unbuffered hand them here instead.
 * Out of line so that the pong_ramlog_putc body is compiled once (the image sits at its span guard).
 */
static __attribute__((noinline)) void
pong_ramlog_puts(const char *s, int n)
{
#if defined(__arm64__)
	/*
	 * Up to 64 characters at a time: the lock, the cursors of all copies and the watchdog once for each piece instead of for
	 * each character. A character cost 4 us that way, and launchd a quarter of its time while macOS starts (notes/bootspeed).
	 */
	while (n > 0 && __atomic_load_n(&pong_log_ready, __ATOMIC_ACQUIRE)) {
		const int part = n < 64 ? n : 64;
		boolean_t saved;
		if (pong_log_try(&saved, kernel_debugger_entry_count || pong_panic_reset_ran ? 4 : 4096)) {
			for (int i = 0; i < part; i++) {
				const char c = s[i];
				const uint32_t pos = __atomic_load_n(&pong_count_line_len, __ATOMIC_RELAXED);
				pong_log_byte_locked(c, false);
				/* Console lines, as in pong_raw_putc(). */
				if (c == '\n') {
					pong_count_console_line(pong_count_line, pos);
					__atomic_store_n(&pong_count_line_len, 0u, __ATOMIC_RELAXED);
				} else if (pos < sizeof(pong_count_line)) {
					pong_count_line[pos] = c;
					__atomic_store_n(&pong_count_line_len, pos + 1u, __ATOMIC_RELAXED);
				}
			}
			if (pong_md_hdr != NULL) {
				pong_md_hdr[1] = pong_md_next;
				pong_md_hdr[2] = pong_md_used;
			}
			for (uint32_t i = 0; i < pong_ro_rings; i++) {
				pong_ring_hdr((volatile uint32_t *)(uintptr_t)pong_ro_ring[i], pong_ro_next, pong_ro_used);
			}
			__atomic_store_n(&pong_last_out, pong_cnt(), __ATOMIC_RELAXED);
			pong_log_end(saved);
			if (pong_wdt_on) {
				pong_wdt_pet();
			}
		} else {
			(void)__atomic_fetch_add(&pong_log_drops, (uint32_t)part, __ATOMIC_RELAXED);
		}
		s += part;
		n -= part;
	}
	pong_log_knock();
#else
	(void)s;
	(void)n;
#endif
}

/**
 * Helper function for outputting a character to the underlying console
 * (either video or serial) with the possibility of sleeping waiting for
 * an interrupt indicating the console is ready.
 *
 * @note assumes console_ring.read lock is held if poll == false
 *
 * @param c The character to print.
 * @param poll Whether or not this call should poll instead of going to sleep
 *             waiting for an interrupt when the hardware device isn't ready
 */
static inline void
_cnputc(char c, bool poll)
{
	pong_ramlog_putc(c);
	if (boot_progress_active()) { boot_progress_putc(c); return; }
	bool in_debugger = (kernel_debugger_entry_count > 0);
	const uint32_t idx = get_cons_ops_index();

	poll = poll || in_debugger;

	if (c == '\n') {
		_cnputc('\r', poll);
	}

	cons_ops[idx].putc(c, poll);
	if (console_mirror) {
		cons_ops[idx == SERIAL_CONS_OPS ? VC_CONS_OPS : SERIAL_CONS_OPS].putc(c, poll);
	}
}

/**
 * Helper function for outputting characters directly to the underlying console
 * (either video or serial).
 *
 * @note disableConsoleOutput is to be used only by core console and init accessors
 *       such as this function. Returns early if the serial output is disabled.
 *
 * @param c The array of characters to print.
 * @param poll Whether or not this call should poll instead of going to sleep
 *             waiting for an interrupt when the hardware device isn't ready
 * @param size The number of characters to print to the console.
 */
static inline void
_cnputs(char *c, int size, bool poll)
{
	if (disableConsoleOutput) {
		pong_ramlog_puts(c, size);
		return;
	}

	assert(c != NULL);

	while (size-- > 0) {
		_cnputc(*c, poll);
		c++;
	}
#if defined(__arm64__)
	pong_log_knock();
#endif
}

/**
 * Attempt to reserve space for a number of characters in the console ring
 * buffer. Space in the ring buffer must be reserved before new characters can
 * be entered.
 *
 * Every call to this function should be paired with a corresponding call to
 * console_ring_unreserve_space().
 *
 * @note If space is successfully reserved, this will disable preemption because
 *       otherwise, console_ring_try_empty() could take arbitrarily long.
 *
 * @param nchars The number of characters to reserve.
 *
 * @return If the wanted number of characters could not be reserved, then return
 *         NULL. Otherwise, return a pointer to the beginning of the reserved
 *         space.
 */
static inline char*
console_ring_reserve_space(int nchars)
{
	char *write_ptr = NULL;
	lck_ticket_lock(&console_ring.write_lock, &console_lck_grp);
	if ((console_ring.len - console_ring.used) >= nchars) {
		console_ring.used += nchars;
		mp_disable_preemption();
		os_atomic_inc(&console_ring.nreserved, relaxed);

		/* Return out the pointer to the beginning of the just reserved space. */
		write_ptr = console_ring.write_ptr;

		/* Move the console ring's write pointer to the beginning of the next free space. */
		const ptrdiff_t write_index = console_ring.write_ptr - console_ring.buffer;
		console_ring.write_ptr = console_ring.buffer + ((write_index + nchars) % console_ring.len);
	}
	lck_ticket_unlock(&console_ring.write_lock);
	return write_ptr;
}

/**
 * Decrement the number of reserved spaces in the console ring (now that the data
 * has been written) and re-enable preemption.
 *
 * Every call to this function should be paired with a corresponding call to
 * console_ring_reserve_space().
 */
static inline void
console_ring_unreserve_space(void)
{
	assert(console_ring.nreserved > 0);

	os_atomic_dec(&console_ring.nreserved, relaxed);
	mp_enable_preemption();
}

/**
 * Write a single character into the console ring buffer and handle moving the
 * write pointer circularly around the buffer.
 *
 * @note Space to write this character must have already been reserved using
 *       console_ring_reserve_space().
 *
 * @param write_ptr Pointer into the reserved space in the buffer to write the
 *                  character. This pointer will get moved to the next valid
 *                  location to write a character so the same pointer can be
 *                  passed into subsequent calls to write multiple characters.
 * @param ch The character to insert into the ring buffer.
 */
static inline void
console_ring_put(char **write_ptr, char ch)
{
	assert(console_ring.nreserved > 0);
	**write_ptr = ch;
	++(*write_ptr);
	if ((*write_ptr - console_ring.buffer) == console_ring.len) {
		*write_ptr = console_ring.buffer;
	}
}

/**
 * Attempt to drain the console ring buffer if no other CPUs are already doing
 * so.
 *
 * @param fail_fast If true, this function returns immediately instead of
 *                  sleeping if the thread fails to acquire the console flush
 *                  mutex.
 *
 * @note This function should not be called with preemption disabled.
 *
 * @note To prevent one CPU from holding the console lock for too long, only
 *       MAX_FLUSH_SIZE_LOCK_HELD number of characters can be drained at a time
 *       with the lock held. The lock will be dropped between each drain of size
 *       MAX_FLUSH_SIZE_LOCK_HELD to allow another CPU to grab the lock. If
 *       another CPU grabs the lock, then the original thread can stop draining
 *       and return instead of sleeping for the lock.
 *
 * @note To prevent one thread from being the drain thread for too long (presumably
 *       that thread has other things it wants to do besides draining serial), the
 *       total number of characters a single call to this function can drain is
 *       restricted to MAX_TOTAL_FLUSH_SIZE.
 */
static void
console_ring_try_empty(bool fail_fast)
{
	char flush_buf[MAX_FLUSH_SIZE_LOCK_HELD];

	int nchars_out       = 0;
	int total_chars_out  = 0;
	int size_before_wrap = 0;
	bool in_debugger = (kernel_debugger_entry_count > 0);

	if (__improbable(!console_io_allowed()) || (!in_debugger && get_preemption_level() != 0)) {
		return;
	}

	do {
		if (__probable(!in_debugger) && fail_fast && !lck_mtx_try_lock(&console_ring.flush_lock)) {
			return;
		} else if (__probable(!in_debugger) && !fail_fast) {
			lck_mtx_lock(&console_ring.flush_lock);
		}

		if (__probable(!in_debugger)) {
			lck_ticket_lock(&console_ring.write_lock, &console_lck_grp);

			/**
			 * If we've managed to grab the write lock, but there's still space
			 * reserved in the buffer, then other CPUs are actively writing into
			 * the ring, wait for them to finish.
			 */
			while (os_atomic_load(&console_ring.nreserved, relaxed) > 0) {
				cpu_pause();
			}
		}

		/* Try small chunk at a time, so we allow writes from other cpus into the buffer. */
		nchars_out = MIN(console_ring.used, (int)sizeof(flush_buf));

		/* Account for data to be read before wrap around. */
		size_before_wrap = (int)((console_ring.buffer + console_ring.len) - console_ring.read_ptr);
		if (nchars_out > size_before_wrap) {
			nchars_out = size_before_wrap;
		}

		/**
		 * Copy the characters to be drained into a separate flush buffer, and
		 * move the console read pointer to the next chunk of data that needs to
		 * be drained.
		 */
		if (nchars_out > 0) {
			memcpy(flush_buf, console_ring.read_ptr, nchars_out);
			const ptrdiff_t read_index = console_ring.read_ptr - console_ring.buffer;
			console_ring.read_ptr = console_ring.buffer + ((read_index + nchars_out) % console_ring.len);
			console_ring.used -= nchars_out;
		}

		if (__probable(!in_debugger)) {
			lck_ticket_unlock(&console_ring.write_lock);
		}

		/**
		 * Output characters to the underlying console (serial/video). We should
		 * only poll if the console is suspended.
		 */
		if (nchars_out > 0) {
			total_chars_out += nchars_out;
			_cnputs(flush_buf, nchars_out, console_suspended);
		}

		if (__probable(!in_debugger)) {
			lck_mtx_unlock(&console_ring.flush_lock);
		}

		/**
		 * Prevent this thread from sleeping on the lock again if another thread
		 * grabs it after we drop it.
		 */
		fail_fast = true;

		/*
		 * In case we end up being the console drain thread for far too long,
		 * break out. Except in panic/suspend cases where we should clear out
		 * the full buffer.
		 */
		if (!console_suspended && (total_chars_out >= MAX_TOTAL_FLUSH_SIZE)) {
			break;
		}
	} while (nchars_out > 0);
}

/**
 * Notify the console subystem that all following console writes should skip
 * synchronization and get outputted directly to the underlying console. This is
 * important for cases like panic/stackshots and going down for sleep where
 * assumptions about the state of the system could cause hangs or nested panics.
 */
void
console_suspend()
{
	console_suspended = true;
	console_ring_try_empty(false);
}

/**
 * Notify the console subsystem that it is now safe to use the console ring
 * buffer synchronization when writing console data.
 */
void
console_resume()
{
	console_suspended = false;
}

/**
 * Write a string of characters to the underlying video or serial console in a
 * synchronized manner. By synchronizing access to a global console buffer, this
 * prevents the serial output from appearing interleaved to the end user when
 * multiple CPUs are outputting to the console at the same time.
 *
 * @note It's safe to call this function even before the console buffer has been
 *       initialized. In that case, the data will be sent directly to the
 *       underlying console with no buffering. This is the same for when the
 *       console is suspended.
 *
 * @note disableConsoleOutput is to be used only by core console and init accessors
 *       such as this function. Returns early if the serial output is disabled and
 *       skips lock acquisition.
 *
 * @param str The string of characters to print.
 * @param size The number of characters in `str` to print.
 */
void
console_write(char *str, int size)
{
	/*
	 * pong (Astra round 10): with output disabled, keep the normal queue and drain policy, so the ring drain reaches
	 * the RAM log at _cnputs, serialized as before. Only an interrupt-disabled caller is still dropped here, where
	 * console_io_allowed() would otherwise panic; early, suspended and PPL output goes direct to _cnputs as usual.
	 */
	if (disableConsoleOutput && !console_suspended && is_console_initialized() &&
	    !pmap_in_ppl() && startup_phase >= STARTUP_SUB_EARLY_BOOT && !ml_get_interrupts_enabled()) {
		return;
	}

	assert(str != NULL);

	char *write_ptr = NULL;
	int chunk_size = CPU_CONS_BUF_SIZE;
	int i = 0;

	if (__improbable(console_suspended || !is_console_initialized() || pmap_in_ppl())) {
		/*
		 * Output directly to console in the following cases:
		 * 1. If this is early in boot before the console has been initialized.
		 * 2. If we're heading into suspend.
		 * 3. If we're in the kernel debugger for a panic/stackshot. If any of
		 *    the other cores happened to halt while holding any of the console
		 *    locks, attempting to use the normal path will result in sadness.
		 * 4. If we're in the PPL. As we synchronize the ring buffer with a
		 *    mutex and preemption is disabled in the PPL, any writes must go
		 *    directly to the hardware device.
		 */
		_cnputs(str, size, true);
		return;
	} else if (__improbable(!console_io_allowed())) {
		return;
	}

	while (size > 0) {
		/**
		 * Restrict the maximum number of characters that can be reserved at
		 * once. This helps prevent one CPU from reserving too much and starving
		 * out the other CPUs.
		 */
		if (size < chunk_size) {
			chunk_size = size;
		}

		/**
		 * Attempt to reserve space in the ring buffer and if that fails, then
		 * keep attempting to drain the ring buffer until there's enough space.
		 * We can't flush the serial console with preemption disabled so return
		 * early to drop the message in that case.
		 */
		while ((write_ptr = console_ring_reserve_space(chunk_size)) == NULL) {
			if (get_preemption_level() != 0) {
				return;
			}

			console_ring_try_empty(false);
		}

		for (i = 0; i < chunk_size; i++) {
			console_ring_put(&write_ptr, str[i]);
		}

		console_ring_unreserve_space();
		str = &str[i];
		size -= chunk_size;
	}

	/* Do good faith flush if preemption is not disabled */
	if (get_preemption_level() == 0) {
		console_ring_try_empty(true);
	}
}

/**
 * Output a character directly to the underlying console (either video or serial).
 * This directly bypasses the console serial buffer (as provided by console_write())
 * and all of the synchronization that provides.
 *
 * @note This function can cause serial data to get printed interleaved if being
 *       called on multiple CPUs at the same time. Only use this function if
 *       there's a specific reason why this serial data can't get synchronized
 *       through the console buffer.
 *
 * @note disableConsoleOutput is to be used only by core console and init accessors
 *       such as this function. Returns early if the serial output is disabled.
 *
 * @param c The character to print.
 */
void
console_write_unbuffered(char c)
{
	if (disableConsoleOutput) {
		pong_ramlog_puts(&c, 1);
		return;
	}

	_cnputc(c, true);
}

/**
 * Write a single character to the selected console (video or serial).
 *
 * @param c The character to print.
 */
void
console_write_char(char c)
{
	console_write(&c, 1);
}

/**
 * Wrapper around the platform-dependent serial input method which handles
 * waiting for a new character and checking for the NMI string.
 *
 * @param wait True if this function should block until a character appears.
 *
 * @return The character if one was read, -1 otherwise.
 */
int
_serial_getc(bool wait)
{
	int c = -1;

	do {
		c = serial_getc();
	} while (wait && c < 0);

	/* Check for the NMI string. */
	if (c == nmi_string[nmi_counter]) {
		nmi_counter++;
		if (nmi_counter == NMI_STRING_SIZE) {
			/* We've got the NMI string, now do an NMI. */
			Debugger("Automatic NMI");
			nmi_counter = 0;
			return '\n';
		}
	} else if (c != -1) {
		nmi_counter = 0;
	}

	return c;
}

/**
 * Typically the video console doesn't support input, but we call into the
 * pexpert to give each platform an opportunity to provide console input through
 * alternative methods if it so desires.
 *
 * Usually a platform will either not provide any input, or will grab input from
 * the serial driver.
 *
 * @return The character if one was read, or -1 otherwise.
 */
int
_vcgetc(__unused bool wait)
{
	char c;

	if (0 == PE_stub_poll_input(0, &c)) {
		return c;
	} else {
		return -1;
	}
}

/**
 * Block until a character is available from the console and return it.
 *
 * @return The character retrieved from the console.
 */
int
console_read_char(void)
{
	const uint32_t idx = get_cons_ops_index();
	return cons_ops[idx].getc(true);
}

/**
 * Attempt to read a character from the console, and if one isn't available,
 * then return immediately.
 *
 * @return The character if one is available, -1 otherwise.
 */
int
console_try_read_char(void)
{
	const uint32_t idx = get_cons_ops_index();
	return cons_ops[idx].getc(false);
}

#ifdef CONFIG_XNUPOST
static uint32_t cons_test_ops_count = 0;

/*
 * Log to console by multiple methods - printf, unbuffered write, console_write()
 */
static void
log_to_console_func(void * arg __unused, wait_result_t wres __unused)
{
	uint64_t thread_id = current_thread()->thread_id;
	char somedata[10] = "123456789";
	for (int i = 0; i < 26; i++) {
		os_atomic_inc(&cons_test_ops_count, relaxed);
		printf(" thid: %llu printf iteration %d\n", thread_id, i);
		console_write_unbuffered((char)('A' + i));
		console_write_unbuffered('\n');
		console_write((char *)somedata, sizeof(somedata));
		delay(10);
	}
	printf("finished the log_to_console_func operations\n\n");
}

/* Test that outputting to the console can occur on multiple threads at the same time. */
kern_return_t
console_serial_parallel_log_tests(void)
{
	thread_t thread;
	kern_return_t kr;
	cons_test_ops_count = 0;

	kr = kernel_thread_start(log_to_console_func, NULL, &thread);
	T_ASSERT_EQ_INT(kr, KERN_SUCCESS, "kernel_thread_start returned successfully");

	delay(100);

	log_to_console_func(NULL, 0);

	/* wait until other thread has also finished */
	while (cons_test_ops_count < 52) {
		delay(1000);
	}

	thread_deallocate(thread);
	T_LOG("parallel_logging tests is now complete. From this point forward we expect full lines\n");
	return KERN_SUCCESS;
}

/* Basic serial test that prints serial output through various methods (printf/T_LOG). */
kern_return_t
console_serial_test(void)
{
	unsigned long i;
	char buffer[CPU_CONS_BUF_SIZE];

	T_LOG("Checking console_ring status.");
	T_ASSERT_EQ_INT(console_ring.len, KERN_CONSOLE_RING_SIZE, "Console ring size is not correct.");

	/* setup buffer to be chars */
	for (i = 0; i < CPU_CONS_BUF_SIZE; i++) {
		buffer[i] = (char)('0' + (i % 10));
	}
	buffer[CPU_CONS_BUF_SIZE - 1] = '\0';

	T_LOG("Printing %d char string to serial one char at a time.", CPU_CONS_BUF_SIZE);
	for (i = 0; i < CPU_CONS_BUF_SIZE; i++) {
		printf("%c", buffer[i]);
	}
	printf("End\n");
	T_LOG("Printing %d char string to serial as a whole", CPU_CONS_BUF_SIZE);
	printf("%s\n", buffer);

	T_LOG("Using console_write call repeatedly for 100 iterations");
	for (i = 0; i < 100; i++) {
		console_write(&buffer[0], 14);
		if ((i % 6) == 0) {
			printf("\n");
		}
	}
	printf("\n");

	T_LOG("Using T_LOG to print buffer %s", buffer);
	return KERN_SUCCESS;
}
#endif
