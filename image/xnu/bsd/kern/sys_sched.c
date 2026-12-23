/*
 * Copyright (c) 2025 Apple Inc. All rights reserved.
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


#include <pexpert/pexpert.h>
#include <machine/smp.h>

#include <sys/sysctl.h>

#include <kern/sched_hygiene.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#if __AMP__ && defined(BCM2837)
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <libkern/libkern.h>
#include <machine/atomic.h>
#include <machine/machine_routines.h>
#endif /* __AMP__ && defined(BCM2837) */

#if DEVELOPMENT || DEBUG

extern int32_t sysctl_get_bound_cpuid(void);
extern kern_return_t sysctl_thread_bind_cpuid(int32_t cpuid);
static int
sysctl_kern_sched_thread_bind_cpu SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)

	/*
	 * DO NOT remove this bootarg guard or make this non-development.
	 * This kind of binding should only be used for tests and
	 * experiments in a custom configuration, never shipping code.
	 */

	if (!PE_parse_boot_argn("enable_skstb", NULL, 0)) {
		return ENOENT;
	}

	int32_t cpuid = sysctl_get_bound_cpuid();

	int32_t new_value;
	int changed;
	int error = sysctl_io_number(req, cpuid, sizeof(cpuid), &new_value, &changed);
	if (error) {
		return error;
	}

	if (changed) {
		kern_return_t kr = sysctl_thread_bind_cpuid(new_value);

		if (kr == KERN_NOT_SUPPORTED) {
			return ENOTSUP;
		}

		if (kr == KERN_INVALID_VALUE) {
			return ERANGE;
		}
	}

	return error;
}

SYSCTL_PROC(_kern, OID_AUTO, sched_thread_bind_cpu, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    0, 0, sysctl_kern_sched_thread_bind_cpu, "I", "");

#if __AMP__

errno_t mach_to_bsd_errno(kern_return_t mach_err);

extern char sysctl_get_bound_pset_type(void);
static int
sysctl_kern_sched_thread_bind_pset_type SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	char buff[4];

	if (!PE_parse_boot_argn("enable_skstb", NULL, 0)) {
		return ENOENT;
	}

	int error = SYSCTL_IN(req, buff, 1);
	if (error) {
		return error;
	}
	char pset_type = buff[0];

	if (!req->newptr) {
		goto out;
	}

	kern_return_t kr = thread_soft_bind_pset_type(current_thread(), pset_type);
	if (kr != KERN_SUCCESS) {
		return mach_to_bsd_errno(kr);
	}

out:
	buff[0] = sysctl_get_bound_pset_type();

	return SYSCTL_OUT(req, buff, 1);
}

SYSCTL_PROC(_kern, OID_AUTO, sched_thread_bind_pset_type,
    CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_LOCKED,
    0, 0, sysctl_kern_sched_thread_bind_pset_type, "A", "");
SYSCTL_PROC(_kern, OID_AUTO, sched_thread_bind_cluster_type, /* alias for sched_thread_bind_pset_type */
    CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_LOCKED,
    0, 0, sysctl_kern_sched_thread_bind_pset_type, "A", "");

extern char sysctl_get_task_pset_type(void);
extern kern_return_t sysctl_task_set_pset_type(char pset_type_char);
static int
sysctl_kern_sched_task_set_pset_type SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	char buff[4];

	if (!PE_parse_boot_argn("enable_skstsct", NULL, 0)) {
		return ENOENT;
	}

	int error = SYSCTL_IN(req, buff, 1);
	if (error) {
		return error;
	}
	char pset_type = buff[0];

	if (!req->newptr) {
		goto out;
	}

	kern_return_t kr = sysctl_task_set_pset_type(pset_type);
	if (kr != KERN_SUCCESS) {
		return mach_to_bsd_errno(kr);
	}

out:
	pset_type = sysctl_get_task_pset_type();
	buff[0] = pset_type;

	return SYSCTL_OUT(req, buff, 1);
}

SYSCTL_PROC(_kern, OID_AUTO, sched_task_set_pset_type,
    CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_LOCKED,
    0, 0, sysctl_kern_sched_task_set_pset_type, "A", "");
SYSCTL_PROC(_kern, OID_AUTO, sched_task_set_cluster_type, /* alias for sched_task_set_pset_type */
    CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_LOCKED,
    0, 0, sysctl_kern_sched_task_set_pset_type, "A", "");

extern pset_id_t thread_bound_pset_id(thread_t);
static int
sysctl_kern_sched_thread_bind_pset_id SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	if (!PE_parse_boot_argn("enable_skstb", NULL, 0)) {
		return ENOENT;
	}

	thread_t self = current_thread();
	int32_t old_value = thread_bound_pset_id(self);
	int32_t new_value;
	int changed;
	int error = sysctl_io_number(req, old_value, sizeof(old_value), &new_value, &changed);
	if (error) {
		return error;
	}

	if (changed) {
		/*
		 * Note, this binds the thread to the pset without passing the
		 * THREAD_BIND_ELIGIBLE_ONLY option, which means we won't check
		 * whether the thread is otherwise eligible to run on that pset--
		 * we will send it there regardless.
		 */
		pset_id_t new_pset_id;
		if (new_value == (int32_t)-1) { /* bincompat for clients who pass -1 as "unbind" */
			new_pset_id = THREAD_BOUND_PSET_NONE;
		} else {
			new_pset_id = (pset_id_t)new_value;
		}

		kern_return_t kr = thread_soft_bind_pset_id(self, new_pset_id, 0);
		if (kr == KERN_INVALID_VALUE) {
			return ERANGE;
		}

		if (kr != KERN_SUCCESS) {
			return EINVAL;
		}
	}

	return error;
}
SYSCTL_PROC(_kern, OID_AUTO, sched_thread_bind_pset_id,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    0, 0, sysctl_kern_sched_thread_bind_pset_id, "I", "");

extern unsigned int pset_cluster_id(processor_set_t);
extern processor_set_t pset_for_id_checked(pset_id_t);
extern kern_return_t thread_soft_bind_cluster_id(thread_t thread, uint32_t cluster_id, thread_bind_option_t options);

/*
 * Binding to a cluster by ID will find the first processor in the cluster and
 * bind to its pset.
 */
static int
sysctl_kern_sched_thread_bind_cluster_id SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	if (!PE_parse_boot_argn("enable_skstb", NULL, 0)) {
		return ENOENT;
	}

	thread_t self = current_thread();
	pset_id_t pset_id = thread_bound_pset_id(self);
	int32_t old_value = (pset_id == PSET_ID_INVALID)
	    ? THREAD_BOUND_CLUSTER_NONE
	    : pset_cluster_id(pset_for_id_checked(pset_id));
	int32_t new_value;
	int changed;
	int error = sysctl_io_number(req, old_value, sizeof(old_value), &new_value, &changed);
	if (error) {
		return error;
	}

	if (changed) {
		/*
		 * Note, this binds the thread to the pset without passing the
		 * THREAD_BIND_ELIGIBLE_ONLY option, which means we won't check
		 * whether the thread is otherwise eligible to run on that pset--
		 * we will send it there regardless.
		 */
		kern_return_t kr = thread_soft_bind_cluster_id(self, new_value, 0);
		if (kr == KERN_INVALID_VALUE) {
			return ERANGE;
		}

		if (kr != KERN_SUCCESS) {
			return EINVAL;
		}
	}

	return 0;
}
SYSCTL_PROC(_kern, OID_AUTO, sched_thread_bind_cluster_id,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    0, 0, sysctl_kern_sched_thread_bind_cluster_id, "I", "");

#if CONFIG_SCHED_EDGE

extern int sched_edge_migrate_ipi_immediate;
SYSCTL_INT(_kern, OID_AUTO, sched_edge_migrate_ipi_immediate, CTLFLAG_RW | CTLFLAG_LOCKED, &sched_edge_migrate_ipi_immediate, 0, "Edge Scheduler uses immediate IPIs for migration event based on execution latency");

#endif /* CONFIG_SCHED_EDGE */

#endif /* __AMP__ */

extern int timeouts_are_fatal;
EXPERIMENT_FACTOR_INT(timeouts_are_fatal, &timeouts_are_fatal, 0, 1,
    "Do timeouts panic or emit telemetry (0: telemetry, 1: panic)");

#if SCHED_HYGIENE_DEBUG

SYSCTL_QUAD(_kern, OID_AUTO, interrupt_masked_threshold_mt, CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_LEGACY_EXPERIMENT,
    &interrupt_masked_timeout,
    "Interrupt masked duration after which a tracepoint is emitted or the device panics (in mach timebase units)");

SYSCTL_INT(_kern, OID_AUTO, interrupt_masked_debug_mode, CTLFLAG_RW | CTLFLAG_LOCKED,
    &interrupt_masked_debug_mode, 0,
    "Enable interrupt masked tracing or panic (0: off, 1: trace, 2: panic)");

SYSCTL_QUAD(_kern, OID_AUTO, sched_preemption_disable_threshold_mt, CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_LEGACY_EXPERIMENT,
    &sched_preemption_disable_threshold_mt,
    "Preemption disablement duration after which a tracepoint is emitted or the device panics (in mach timebase units)");

SYSCTL_INT(_kern, OID_AUTO, sched_preemption_disable_debug_mode, CTLFLAG_RW | CTLFLAG_LOCKED,
    &sched_preemption_disable_debug_mode, 0,
    "Enable preemption disablement tracing or panic (0: off, 1: trace, 2: panic)");

static int
sysctl_sched_preemption_disable_stats(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
	extern unsigned int preemption_disable_get_max_durations(uint64_t *durations, size_t count);
	extern void preemption_disable_reset_max_durations(void);

	uint64_t stats[MAX_CPUS]; // maximum per CPU

	unsigned int ncpus = preemption_disable_get_max_durations(stats, MAX_CPUS);
	if (req->newlen > 0) {
		/* Reset when attempting to write to the sysctl. */
		preemption_disable_reset_max_durations();
	}

	return sysctl_io_opaque(req, stats, ncpus * sizeof(uint64_t), NULL);
}

SYSCTL_PROC(_kern, OID_AUTO, sched_preemption_disable_stats,
    CTLTYPE_OPAQUE | CTLFLAG_RW | CTLFLAG_LOCKED,
    0, 0, sysctl_sched_preemption_disable_stats, "I", "Preemption disablement statistics");

#endif /* SCHED_HYGIENE_DEBUG */

extern void sysctl_task_set_no_smt(char no_smt);
extern char sysctl_task_get_no_smt(void);

static int
sysctl_kern_sched_task_set_no_smt SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	char buff[4];

	int error = SYSCTL_IN(req, buff, 1);
	if (error) {
		return error;
	}
	char no_smt = buff[0];

	if (!req->newptr) {
		goto out;
	}

	sysctl_task_set_no_smt(no_smt);
out:
	no_smt = sysctl_task_get_no_smt();
	buff[0] = no_smt;

	return SYSCTL_OUT(req, buff, 1);
}

SYSCTL_PROC(_kern, OID_AUTO, sched_task_set_no_smt, CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_ANYBODY,
    0, 0, sysctl_kern_sched_task_set_no_smt, "A", "");

#if CONFIG_SCHED_SMT
static int
sysctl_kern_sched_thread_set_no_smt(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
	int new_value, changed;
	int old_value = thread_get_no_smt() ? 1 : 0;
	int error = sysctl_io_number(req, old_value, sizeof(int), &new_value, &changed);

	if (changed) {
		thread_set_no_smt(!!new_value);
	}

	return error;
}
#else /* CONFIG_SCHED_SMT */
static int
sysctl_kern_sched_thread_set_no_smt(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, __unused struct sysctl_req *req)
{
	return 0;
}
#endif /* CONFIG_SCHED_SMT*/

SYSCTL_PROC(_kern, OID_AUTO, sched_thread_set_no_smt,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_ANYBODY,
    0, 0, sysctl_kern_sched_thread_set_no_smt, "I", "");

#if CONFIG_SCHED_RT_ALLOW

#if DEVELOPMENT || DEBUG
#define RT_ALLOW_CTLFLAGS CTLFLAG_RW
#else /* DEVELOPMENT || DEBUG */
#define RT_ALLOW_CTLFLAGS CTLFLAG_RD
#endif /* DEVELOPMENT || DEBUG */

static int
sysctl_kern_rt_allow_limit_percent(__unused struct sysctl_oid *oidp,
    __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
	extern uint8_t rt_allow_limit_percent;

	int new_value = 0;
	int old_value = rt_allow_limit_percent;
	int changed = 0;

	int error = sysctl_io_number(req, old_value, sizeof(old_value),
	    &new_value, &changed);
	if (error != 0) {
		return error;
	}

	/* Only accept a percentage between 1 and 99 inclusive. */
	if (changed) {
		if (new_value >= 100 || new_value <= 0) {
			return EINVAL;
		}

		rt_allow_limit_percent = (uint8_t)new_value;
	}

	return 0;
}

SYSCTL_PROC(_kern, OID_AUTO, rt_allow_limit_percent,
    RT_ALLOW_CTLFLAGS | CTLTYPE_INT | CTLFLAG_LOCKED,
    0, 0, sysctl_kern_rt_allow_limit_percent, "I", "");

static int
sysctl_kern_rt_allow_limit_interval_ms(__unused struct sysctl_oid *oidp,
    __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
	extern uint16_t rt_allow_limit_interval_ms;

	uint64_t new_value = 0;
	uint64_t old_value = rt_allow_limit_interval_ms;
	int changed = 0;

	int error = sysctl_io_number(req, old_value, sizeof(old_value),
	    &new_value, &changed);
	if (error != 0) {
		return error;
	}

	/* Value is in ns. Must be at least 1ms. */
	if (changed) {
		if (new_value < 1 || new_value > UINT16_MAX) {
			return EINVAL;
		}

		rt_allow_limit_interval_ms = (uint16_t)new_value;
	}

	return 0;
}

SYSCTL_PROC(_kern, OID_AUTO, rt_allow_limit_interval_ms,
    RT_ALLOW_CTLFLAGS | CTLTYPE_QUAD | CTLFLAG_LOCKED,
    0, 0, sysctl_kern_rt_allow_limit_interval_ms, "Q", "");

#endif /* CONFIG_SCHED_RT_ALLOW */


#endif /* DEVELOPMENT || DEBUG */

#if __AMP__ && defined(BCM2837)
/*
 * pong: Edge scheduler policy and report, and the CPU clock domains. All writes need root.
 *   kern.pong_edge                text report: policy, matrix, time and runs per CPU and QoS bucket, move counters
 *   kern.pong_edge_buckets        bit per bucket (1 fix, 2 fg, 4 in, 8 df, 0x10 ut, 0x20 bg) that prefers the Cortex-A510
 *   kern.pong_edge_spill          P cores full: threads may go to the A510s
 *   kern.pong_edge_overflow       A510s full: threads that prefer them may go to the P cores
 *   kern.pong_edge_prime*         which threads get the Cortex-X2 first, see sched_clutch.c
 *   kern.pong_cpuclk              text report of the three CPU clock domains, reads only
 *   kern.pong_cpuclk_max          bit per domain (1 A510, 2 A710, 4 X2): ask for its highest regular level, see below
 */
extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);     /* machine_routines.h hides it from BSD */
extern bool pong_edge_control(int which, uint32_t value);
extern size_t pong_edge_report(char *buf, size_t size);
extern _Atomic uint32_t pong_edge_e_buckets;
extern int pong_edge_spill, pong_edge_overflow, pong_edge_prime, pong_edge_prime_pct, pong_edge_prime_cpu;

static LCK_GRP_DECLARE(pong_edge_lck_grp, "pong_edge");
static LCK_MTX_DECLARE(pong_edge_mtx, &pong_edge_lck_grp);

#define PONG_EDGE_REPORT_SIZE   8192

static int
sysctl_pong_edge SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	char *text = kalloc_data(PONG_EDGE_REPORT_SIZE, Z_WAITOK | Z_ZERO);
	if (text == NULL) {
		return ENOMEM;
	}
	size_t length = pong_edge_report(text, PONG_EDGE_REPORT_SIZE);
	int error = SYSCTL_OUT(req, text, length + 1);
	kfree_data(text, PONG_EDGE_REPORT_SIZE);
	return error;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_edge, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0,
    sysctl_pong_edge, "A", "pong Edge scheduler report");

static int
sysctl_pong_edge_control SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1)
	const int now = (arg2 == 0) ? (int)os_atomic_load(&pong_edge_e_buckets, relaxed) :
	    (arg2 == 1) ? pong_edge_spill : pong_edge_overflow;
	int value = now, changed = 0;
	int error = sysctl_io_number(req, now, sizeof(now), &value, &changed);
	if (error != 0 || !changed) {
		return error;
	}
	if (value < 0) {
		return EINVAL;
	}
	lck_mtx_lock(&pong_edge_mtx);
	const bool done = pong_edge_control(arg2, (uint32_t)value);
	lck_mtx_unlock(&pong_edge_mtx);
	return done ? 0 : EINVAL;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_edge_buckets, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
    sysctl_pong_edge_control, "I", "pong QoS buckets that prefer the Cortex-A510");
SYSCTL_PROC(_kern, OID_AUTO, pong_edge_spill, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 1,
    sysctl_pong_edge_control, "I", "pong P to E spill");
SYSCTL_PROC(_kern, OID_AUTO, pong_edge_overflow, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 2,
    sysctl_pong_edge_control, "I", "pong E to P overflow and steal");
SYSCTL_INT(_kern, OID_AUTO, pong_edge_prime, CTLFLAG_RW | CTLFLAG_LOCKED, &pong_edge_prime, 0,
    "pong Cortex-X2 first for 0 nobody 1 heavy UI threads 2 heavy threads of default QoS and above");
SYSCTL_INT(_kern, OID_AUTO, pong_edge_prime_pct, CTLFLAG_RW | CTLFLAG_LOCKED, &pong_edge_prime_pct, 0,
    "pong percent of a core that makes a thread heavy");
extern int pong_edge_prime_main;
SYSCTL_INT(_kern, OID_AUTO, pong_edge_prime_main, CTLFLAG_RW | CTLFLAG_LOCKED, &pong_edge_prime_main, 0,
    "pong WindowServer's main thread: 0 like any thread, 1 placed on the Cortex-X2, 2 bound to it");
SYSCTL_INT(_kern, OID_AUTO, pong_edge_prime_cpu, CTLFLAG_RW | CTLFLAG_LOCKED, &pong_edge_prime_cpu, 0,
    "pong CPU number of the Cortex-X2");

/*
 * CPU clock domains (Qualcomm EPSS, "qcom,cpufreq-epss" in Linux; register layout from drivers/cpufreq/qcom-cpufreq-hw.c).
 * The hardware owns the clock, the voltage and their order; software only writes the index of a row of the fused table to
 * PERF_STATE. Rows marked as turbo (core count field 1) are never requested, nor is a row above the domain's cap here,
 * nor one that would lower the running clock. Nothing is written until kern.pong_cpuclk_max is set.
 */
#define PONG_EPSS_ENABLE        0x000
#define PONG_EPSS_DOMAIN_STATE  0x020
#define PONG_EPSS_DCVS_CTRL     0x0b0
#define PONG_EPSS_FREQ_LUT      0x100
#define PONG_EPSS_VOLT_LUT      0x200
#define PONG_EPSS_PERF_STATE    0x320
#define PONG_EPSS_ROWS          40U

static struct pong_cpuclk {
	const char      *name;
	vm_offset_t     phys;
	unsigned int    cores;
	unsigned int    cap_mhz;        /* highest level Linux uses on this phone, rounded up */
	vm_offset_t     base;
	int             saved;          /* the firmware's index + 1 once a request replaced it */
} pong_cpuclk[] = {
	{ .name = "A510", .phys = 0x17d91000, .cores = 4, .cap_mhz = 1810 },
	{ .name = "A710", .phys = 0x17d92000, .cores = 3, .cap_mhz = 2520 },
	{ .name = "X2",   .phys = 0x17d93000, .cores = 1, .cap_mhz = 3010 },
};
#define PONG_CPUCLK_DOMAINS (sizeof(pong_cpuclk) / sizeof(pong_cpuclk[0]))

static uint32_t
pong_cpuclk_read(const struct pong_cpuclk *domain, uint32_t offset)
{
	return ml_io_read32(domain->base + offset);
}

/* A table row's clock: a multiple of the 19.2 MHz crystal, or 300 MHz from GPLL0 when the source field is 0. */
static unsigned int
pong_cpuclk_row_mhz(uint32_t row)
{
	return (row >> 30) ? (row & 0xff) * 192 / 10 : 300;
}

/* Index of the highest regular row within the cap, or -1. The table ends where a clock repeats. */
static int
pong_cpuclk_top(const struct pong_cpuclk *domain)
{
	int top = -1;
	unsigned int previous = 0, best = 0;
	for (uint32_t i = 0; i < PONG_EPSS_ROWS; i++) {
		const uint32_t row = pong_cpuclk_read(domain, PONG_EPSS_FREQ_LUT + i * 4);
		const unsigned int mhz = pong_cpuclk_row_mhz(row);
		if (i > 0 && mhz == previous) {
			break;
		}
		if (((row >> 16) & 7) != 1 && mhz <= domain->cap_mhz && mhz > best) {
			top = (int)i;
			best = mhz;
		}
		previous = mhz;
	}
	return top;
}

static void
pong_cpuclk_write(const struct pong_cpuclk *domain, uint32_t index)
{
	const bool per_core = (pong_cpuclk_read(domain, PONG_EPSS_DCVS_CTRL) & 1) != 0;
	for (unsigned int core = 0; core < (per_core ? domain->cores : 1); core++) {
		ml_io_write32(domain->base + PONG_EPSS_PERF_STATE + core * 4, index);
	}
}

/* Maps the domains on first use. The caller holds pong_edge_mtx. */
static void
pong_cpuclk_map(void)
{
	for (size_t i = 0; i < PONG_CPUCLK_DOMAINS; i++) {
		if (pong_cpuclk[i].base == 0) {
			pong_cpuclk[i].base = ml_io_map(pong_cpuclk[i].phys, 0x1000);
		}
	}
}

static int
sysctl_pong_cpuclk SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	char *text = kalloc_data(PONG_EDGE_REPORT_SIZE, Z_WAITOK | Z_ZERO);
	if (text == NULL) {
		return ENOMEM;
	}
	size_t used = 0;
	lck_mtx_lock(&pong_edge_mtx);
	pong_cpuclk_map();
	for (size_t i = 0; i < PONG_CPUCLK_DOMAINS; i++) {
		const struct pong_cpuclk *domain = &pong_cpuclk[i];
		const uint32_t state = pong_cpuclk_read(domain, PONG_EPSS_DOMAIN_STATE);
		const int top = pong_cpuclk_top(domain);
		used += scnprintf(text + used, PONG_EDGE_REPORT_SIZE - used,
		    "%s enable=0x%x state=0x%x mhz=%u request=%u dcvs=0x%x top=%d top_mhz=%u changed=%d\n", domain->name,
		    pong_cpuclk_read(domain, PONG_EPSS_ENABLE), state, (state & 0xff) * 192 / 10,
		    pong_cpuclk_read(domain, PONG_EPSS_PERF_STATE), pong_cpuclk_read(domain, PONG_EPSS_DCVS_CTRL), top,
		    top < 0 ? 0 : pong_cpuclk_row_mhz(pong_cpuclk_read(domain, PONG_EPSS_FREQ_LUT + (uint32_t)top * 4)), domain->saved != 0);
		used += scnprintf(text + used, PONG_EDGE_REPORT_SIZE - used, " rows index:mhz:mv:turbo");
		unsigned int previous = 0;
		for (uint32_t row = 0; row < PONG_EPSS_ROWS; row++) {
			const uint32_t value = pong_cpuclk_read(domain, PONG_EPSS_FREQ_LUT + row * 4);
			const unsigned int mhz = pong_cpuclk_row_mhz(value);
			if (row > 0 && mhz == previous) {
				break;
			}
			used += scnprintf(text + used, PONG_EDGE_REPORT_SIZE - used, " %u:%u:%u:%u", row, mhz,
			    pong_cpuclk_read(domain, PONG_EPSS_VOLT_LUT + row * 4) & 0xfff, ((value >> 16) & 7) == 1);
			previous = mhz;
		}
		used += scnprintf(text + used, PONG_EDGE_REPORT_SIZE - used, "\n");
	}
	lck_mtx_unlock(&pong_edge_mtx);
	int error = SYSCTL_OUT(req, text, used + 1);
	kfree_data(text, PONG_EDGE_REPORT_SIZE);
	return error;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_cpuclk, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0,
    sysctl_pong_cpuclk, "A", "pong CPU clock domains");

/* Write a bit mask of domains: a set bit requests the highest regular level, a clear bit gives back the firmware's level. */
static int
sysctl_pong_cpuclk_max SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	int now = 0;
	for (size_t i = 0; i < PONG_CPUCLK_DOMAINS; i++) {
		now |= (pong_cpuclk[i].saved != 0) << i;
	}
	int value = now, changed = 0;
	int error = sysctl_io_number(req, now, sizeof(now), &value, &changed);
	if (error != 0 || !changed) {
		return error;
	}
	if (value < 0 || value >= (1 << PONG_CPUCLK_DOMAINS)) {
		return EINVAL;
	}
	lck_mtx_lock(&pong_edge_mtx);
	pong_cpuclk_map();
	for (size_t i = 0; i < PONG_CPUCLK_DOMAINS; i++) {
		struct pong_cpuclk *domain = &pong_cpuclk[i];
		if ((value & (1 << i)) == 0) {
			if (domain->saved != 0) {
				pong_cpuclk_write(domain, (uint32_t)domain->saved - 1);
				domain->saved = 0;
			}
			continue;
		}
		if (domain->saved != 0) {
			continue;
		}
		const int top = pong_cpuclk_top(domain);
		const uint32_t request = pong_cpuclk_read(domain, PONG_EPSS_PERF_STATE);
		const unsigned int running = (pong_cpuclk_read(domain, PONG_EPSS_DOMAIN_STATE) & 0xff) * 192 / 10;
		if ((pong_cpuclk_read(domain, PONG_EPSS_ENABLE) & 1) == 0 || top < 0 || request >= PONG_EPSS_ROWS ||
		    request >= (uint32_t)top ||
		    pong_cpuclk_row_mhz(pong_cpuclk_read(domain, PONG_EPSS_FREQ_LUT + (uint32_t)top * 4)) <= running) {
			continue;       /* off, already there, or a table this code does not understand */
		}
		domain->saved = (int)request + 1;
		pong_cpuclk_write(domain, (uint32_t)top);
	}
	lck_mtx_unlock(&pong_edge_mtx);
	return 0;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_cpuclk_max, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
    sysctl_pong_cpuclk_max, "I", "pong CPU clock domains at their highest regular level");
#endif /* __AMP__ && defined(BCM2837) */
