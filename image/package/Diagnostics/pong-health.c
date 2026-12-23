// SPDX-License-Identifier: BSD-2-Clause-Patent
// pong-health v5: phase-2 owner diagnostic. Keep the six v3 kern.pong_health
// frames (start, two system + interval pairs, coverage). Poll every five seconds
// including while waiting for probes. Flush bounded text together just before
// reset so early evidence survives a busy 262 KB console ring.
#include <dlfcn.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread/qos.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <dirent.h>
#include <errno.h>
#include <libproc.h>
#include <mach/mach.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <mach/mach_time.h>
#include <sys/mount.h>
#include <sys/resource.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>

#define WORDS 28
#define MAGIC 0x31484e4f50ULL /* "PONH1", checked by the kernel */

enum {
	W_MAGIC, W_UPTIME_MS, W_INDEX, W_MISSING, W_PAGE_SIZE, W_FREE, W_ACTIVE, W_INACTIVE, W_WIRED, W_COMPRESSOR,
	W_IN_COMPRESSOR, W_PAGEOUTS, W_SWAPOUTS, W_SWAP_TOTAL, W_SWAP_USED, W_DATA_FREE, W_DATA_TOTAL, W_PROCS, W_VNODES,
	W_FREE_VNODES, W_RECYCLED_VNODES, W_PRESSURE, W_CPU_USER, W_CPU_SYSTEM, W_CPU_IDLE, W_MS_LEVEL, W_REPORTS, W_SWAPFILES,
};
_Static_assert(W_SWAPFILES + 1 == WORDS, "sample layout");

static uint64_t uptime_ms(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000000ULL; }

static void put_sysctl(uint64_t *w, int index, const char *name)
{
	union { uint32_t u32; uint64_t u64; } v = { 0 };
	size_t len = sizeof(v);
	if (sysctlbyname(name, &v, &len, NULL, 0) != 0 || (len != 4 && len != 8)) {
		w[W_MISSING] |= 1ULL << index;
		return;
	}
	w[index] = len == 4 ? v.u32 : v.u64;
}

static void put_count(uint64_t *w, int index, const char *dir, const char *prefix)
{
	DIR *d = opendir(dir);
	if (d == NULL) {
		w[W_MISSING] |= 1ULL << index;
		return;
	}
	uint64_t n = 0;
	for (;;) {
		errno = 0;
		struct dirent *e = readdir(d);
		if (e == NULL) {
			if (errno != 0) {
				w[W_MISSING] |= 1ULL << index;
			}
			break;
		}
		if (e->d_name[0] != '.' && strncmp(e->d_name, prefix, strlen(prefix)) == 0) {
			n++;
		}
	}
	closedir(d);
	w[index] = n;
}

static void sample(uint64_t *w, uint64_t index)
{
	memset(w, 0, WORDS * sizeof(*w));
	w[W_MAGIC] = MAGIC;
	w[W_UPTIME_MS] = uptime_ms();
	w[W_INDEX] = index;

	vm_size_t page = 0;
	if (host_page_size(mach_host_self(), &page) == KERN_SUCCESS) {
		w[W_PAGE_SIZE] = page;
	} else {
		w[W_MISSING] |= 1ULL << W_PAGE_SIZE;
	}
	/* The macOS 27 SDK struct is revision 6 (104 ints); this xnu-12377 kernel answers revision 3 (62) and warns about
	 * larger requests. Revision 1 (38 ints) covers every field read here. */
	_Static_assert(offsetof(vm_statistics64_data_t, total_uncompressed_pages_in_compressor) + sizeof(uint64_t) <=
	    HOST_VM_INFO64_REV1_COUNT * sizeof(integer_t), "revision 1 covers the fields read");
	vm_statistics64_data_t vm = { 0 };
	mach_msg_type_number_t count = HOST_VM_INFO64_REV1_COUNT;
	if (host_statistics64(mach_host_self(), HOST_VM_INFO64, (host_info64_t)&vm, &count) == KERN_SUCCESS &&
	    count >= HOST_VM_INFO64_REV1_COUNT) {
		w[W_FREE] = vm.free_count;
		w[W_ACTIVE] = vm.active_count;
		w[W_INACTIVE] = vm.inactive_count;
		w[W_WIRED] = vm.wire_count;
		w[W_COMPRESSOR] = vm.compressor_page_count;
		w[W_IN_COMPRESSOR] = vm.total_uncompressed_pages_in_compressor;
		w[W_PAGEOUTS] = vm.pageouts;
		w[W_SWAPOUTS] = vm.swapouts;
	} else {
		for (int i = W_FREE; i <= W_SWAPOUTS; i++) {
			w[W_MISSING] |= 1ULL << i;
		}
	}
	struct xsw_usage swap;
	size_t len = sizeof(swap);
	if (sysctlbyname("vm.swapusage", &swap, &len, NULL, 0) == 0 && len == sizeof(swap)) {
		w[W_SWAP_TOTAL] = swap.xsu_total;
		w[W_SWAP_USED] = swap.xsu_used;
	} else {
		w[W_MISSING] |= (1ULL << W_SWAP_TOTAL) | (1ULL << W_SWAP_USED);
	}
	struct statfs fs;
	if (statfs("/System/Volumes/Data", &fs) == 0) {
		w[W_DATA_FREE] = (uint64_t)fs.f_bavail * fs.f_bsize;
		w[W_DATA_TOTAL] = (uint64_t)fs.f_blocks * fs.f_bsize;
	} else {
		w[W_MISSING] |= (1ULL << W_DATA_FREE) | (1ULL << W_DATA_TOTAL);
	}
	/* The NULL query estimates capacity. A full buffer may be truncated. */
	static pid_t pids[4096];
	int procs = proc_listallpids(pids, (int)sizeof(pids));
	if (procs > 0 && (size_t)procs < sizeof(pids) / sizeof(pids[0])) {
		w[W_PROCS] = (uint64_t)procs;
	} else {
		w[W_MISSING] |= 1ULL << W_PROCS;
	}
	put_sysctl(w, W_VNODES, "kern.num_vnodes");
	put_sysctl(w, W_FREE_VNODES, "kern.free_vnodes");
	put_sysctl(w, W_RECYCLED_VNODES, "kern.num_recycledvnodes");
	put_sysctl(w, W_PRESSURE, "kern.memorystatus_vm_pressure_level");
	host_cpu_load_info_data_t cpu;
	count = HOST_CPU_LOAD_INFO_COUNT;
	if (host_statistics(mach_host_self(), HOST_CPU_LOAD_INFO, (host_info_t)&cpu, &count) == KERN_SUCCESS &&
	    count == HOST_CPU_LOAD_INFO_COUNT) {
		w[W_CPU_USER] = (uint64_t)cpu.cpu_ticks[CPU_STATE_USER] + cpu.cpu_ticks[CPU_STATE_NICE];
		w[W_CPU_SYSTEM] = cpu.cpu_ticks[CPU_STATE_SYSTEM];
		w[W_CPU_IDLE] = cpu.cpu_ticks[CPU_STATE_IDLE];
	} else {
		w[W_MISSING] |= (1ULL << W_CPU_USER) | (1ULL << W_CPU_SYSTEM) | (1ULL << W_CPU_IDLE);
	}
	put_sysctl(w, W_MS_LEVEL, "kern.memorystatus_level");
	put_count(w, W_REPORTS, "/Library/Logs/DiagnosticReports", "");
	put_count(w, W_SWAPFILES, "/private/var/vm", "swapfile");
}

#define MAXPROCS 1024

struct proc_rec {
	uint64_t start, name;
	int32_t pid;
	uint32_t live;                          /* seen in the latest poll */
	uint64_t base_user, base_sys, last_user, last_sys; /* Mach ticks */
	uint64_t base_lw, last_lw, base_dio, last_dio;
	uint32_t lw_decreased;
};

static struct proc_rec procs[MAXPROCS];
static int nprocs;
static uint64_t poll_ok, poll_failed, poll_dropped;
static mach_timebase_info_data_t tb;

static uint64_t ticks_to_ms(uint64_t ticks)
{
	return (uint64_t)((unsigned __int128)ticks * tb.numer / tb.denom / 1000000u);
}

/* One pass over all PIDs. baseline: a process seen for the first time starts from its current totals (only at the
 * start); otherwise it was born in the interval and counts from zero. */
static pid_t ws_pid;
static uint64_t ws_start_ms;
static uint64_t next_poll;

static void poll_all(int baseline)
{
	static pid_t pids[4096];
	next_poll = uptime_ms() + 5000;
	ws_pid = 0;
	int n = proc_listallpids(pids, (int)sizeof(pids));
	if (n <= 0 || (size_t)n >= sizeof(pids) / sizeof(pids[0])) {
		poll_failed++;
		return;
	}
	for (int i = 0; i < nprocs; i++) {
		procs[i].live = 0;
	}
	for (int i = 0; i < n; i++) {
		struct rusage_info_v4 ri;
		if (proc_pid_rusage(pids[i], RUSAGE_INFO_V4, (rusage_info_t *)&ri) != 0) {
			poll_failed++;
			continue;
		}
		poll_ok++;
		struct proc_rec *r = NULL;
		for (int j = 0; j < nprocs; j++) {
			if (procs[j].pid == pids[i] && procs[j].start == ri.ri_proc_start_abstime) {
				r = &procs[j];
				break;
			}
		}
		if (r == NULL) {
			if (nprocs >= MAXPROCS) {
				poll_dropped++;
				continue;
			}
			r = &procs[nprocs++];
			memset(r, 0, sizeof(*r));
			r->pid = pids[i];
			r->start = ri.ri_proc_start_abstime;
			if (baseline) {
				r->base_user = ri.ri_user_time;
				r->base_sys = ri.ri_system_time;
				r->base_lw = ri.ri_logical_writes;
				r->base_dio = ri.ri_diskio_byteswritten;
			}
		}
		/* An exec preserves PID and start time. Keep the last successful name. */
		char name[2 * MAXCOMLEN + 1] = { 0 };
		if (proc_name(pids[i], name, sizeof(name)) > 0) {
			memcpy(&r->name, name, sizeof(r->name));
			if (strcmp(name, "WindowServer") == 0) {
				ws_pid = pids[i];
				ws_start_ms = ticks_to_ms(ri.ri_proc_start_abstime);
			}
		}
		if (ri.ri_logical_writes < r->last_lw) {
			r->lw_decreased = 1;
		}
		r->live = 1;
		r->last_user = ri.ri_user_time;
		r->last_sys = ri.ri_system_time;
		r->last_lw = ri.ri_logical_writes;
		r->last_dio = ri.ri_diskio_byteswritten;
	}
}

struct top { uint64_t name, pid, value, key; };

static void top_insert(struct top *t, struct top e)
{
	for (int i = 0; i < 4; i++) {
		if (e.key > t[i].key) {
			for (int j = 3; j > i; j--) {
				t[j] = t[j - 1];
			}
			t[i] = e;
			return;
		}
	}
}

static uint64_t delta(uint64_t last, uint64_t base) { return last > base ? last - base : 0; }

/* Coverage group (12 words) for one interval: elapsed ms, CPU ms of all nonzero PIDs, CPU ms of PID 0 (or ~0 when
 * unread), successful and failed rusage reads, positive logical-write and diskio-write bytes of all processes,
 * 1-minute load average x1000 (HOST_LOAD_INFO, ~0 when unread), WindowServer and loginwindow CPU ms, processes with a
 * logical-write decrease, processes that exited during the interval. */
static void interval_end(uint64_t *w, uint64_t index, uint64_t *group, uint64_t elapsed_ms)
{
	struct top cpu[4] = { 0 }, writes[4] = { 0 };
	uint64_t sum_cpu = 0, pid0_cpu = ~0ULL, lw = 0, dio = 0, ws = 0, lwin = 0, decreased = 0, exited = 0;
	uint64_t windowserver = 0, loginwindow = 0; /* first 8 bytes of the names, as packed by poll_all */
	memcpy(&windowserver, "WindowServer", sizeof(windowserver));
	memcpy(&loginwindow, "loginwindow", sizeof(loginwindow));

	for (int i = 0; i < nprocs; i++) {
		struct proc_rec *r = &procs[i];
		uint64_t user = ticks_to_ms(delta(r->last_user, r->base_user));
		uint64_t sys = ticks_to_ms(delta(r->last_sys, r->base_sys));
		uint64_t wr = r->lw_decreased ? 0 : delta(r->last_lw, r->base_lw);
		if (r->pid == 0) {
			pid0_cpu = user + sys;
		} else {
			sum_cpu += user + sys;
		}
		lw += wr;
		dio += delta(r->last_dio, r->base_dio);
		decreased += r->lw_decreased;
		exited += !r->live;
		if (r->name == windowserver) {
			ws += user + sys;
		} else if (r->name == loginwindow) {
			lwin += user + sys;
		}
		top_insert(cpu, (struct top){ r->name, (uint64_t)r->pid, (user << 32) | (sys & 0xffffffffULL), user + sys });
		top_insert(writes, (struct top){ r->name, (uint64_t)r->pid, wr, wr });
	}
	memset(w, 0, WORDS * sizeof(*w));
	w[W_MAGIC] = MAGIC;
	w[W_UPTIME_MS] = uptime_ms();
	w[W_INDEX] = index | (1ULL << 8);
	w[W_MISSING] = poll_dropped;
	for (int i = 0; i < 4; i++) {
		w[4 + 3 * i] = cpu[i].name;
		w[5 + 3 * i] = cpu[i].pid;
		w[6 + 3 * i] = cpu[i].value;
		w[16 + 3 * i] = writes[i].name;
		w[17 + 3 * i] = writes[i].pid;
		w[18 + 3 * i] = writes[i].value;
	}
	host_load_info_data_t load;
	mach_msg_type_number_t count = HOST_LOAD_INFO_COUNT;
	uint64_t load1 = ~0ULL;
	if (host_statistics(mach_host_self(), HOST_LOAD_INFO, (host_info_t)&load, &count) == KERN_SUCCESS &&
	    count == HOST_LOAD_INFO_COUNT) {
		load1 = (uint64_t)load.avenrun[0];
	}
	uint64_t g[12] = { elapsed_ms, sum_cpu, pid0_cpu, poll_ok, poll_failed, lw, dio, load1, ws, lwin, decreased, exited };
	memcpy(group, g, sizeof(g));
	/* Next interval: live processes start from their latest totals, exited ones are dropped. */
	int kept = 0;
	for (int i = 0; i < nprocs; i++) {
		if (procs[i].live) {
			procs[kept] = procs[i];
			procs[kept].base_user = procs[kept].last_user;
			procs[kept].base_sys = procs[kept].last_sys;
			procs[kept].base_lw = procs[kept].last_lw;
			procs[kept].base_dio = procs[kept].last_dio;
			procs[kept].lw_decreased = 0;
			kept++;
		}
	}
	nprocs = kept;
	poll_ok = poll_failed = 0;
}

/* Keep measurement output away from the console-driven quiet clock. */
static int report(const uint64_t *w)
{
	if (sysctlbyname("kern.pong_health", NULL, NULL, (void *)w, WORDS * sizeof(*w)) == 0) {
		return 0;
	}
	return errno != 0 ? errno : EIO;
}

static void keep_first(int *first_error, int error)
{
	if (*first_error == 0) {
		*first_error = error;
	}
}

#define KIB 1024
#define STOP_MS 550000
static char archive[120 * KIB], output[16 * KIB + 1];
static size_t archived, used, limit;
static int clipped;
static uint64_t started;

static void begin(size_t cap)
{
	started = uptime_ms();
	used = 0;
	clipped = 0;
	limit = cap;
}

static void append(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void append(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(output + used, limit - used + 1, fmt, ap);
	va_end(ap);
	if (n < 0 || (size_t)n > limit - used) {
		clipped = 1;
		used = limit;
	} else {
		used += n;
	}
}

/* bytes = retained body bytes, excluding framing. The console tty is 7-bit.
 * Do not pass terminal control sequences or embedded NULs through it. */
static void end(const char *name, int rc)
{
	char head[128], tail[160];
	for (size_t i = 0; i < used; ++i) {
		unsigned char c = output[i];
		if (c == '\t') output[i] = ' ';
		else if (c != '\n' && (c < 32 || c > 126)) output[i] = '?';
	}
	int h = snprintf(head, sizeof(head), "\npong-probe: begin %s t=%llums\n", name, started);
	int t = snprintf(tail, sizeof(tail), "\npong-probe: end %s rc=%d bytes=%zu truncated=%d dt=%llums\n",
	    name, rc, used, clipped, uptime_ms() - started);
	if (h <= 0 || (size_t)h >= sizeof(head) || t <= 0 || (size_t)t >= sizeof(tail) ||
	    h + used + t > sizeof(archive) - archived) return;
	memcpy(archive + archived, head, h);
	archived += h;
	memcpy(archive + archived, output, used);
	archived += used;
	memcpy(archive + archived, tail, t);
	archived += t;
}

#include "pong-ips.h"

/* XNU 12377 donice -> resetpriority -> task_importance. Children inherit
 * p_nice at fork. Request it again after exec and retain actual readbacks.
 * Spawn QoS clamps on this release only lower the ceiling. */
static struct {
	const char *name;
	pid_t pid;
	int error, nice, read_error;
} priority[12];
static size_t npriority;

static void boost(const char *name, pid_t pid)
{
	int error = setpriority(PRIO_PROCESS, pid, PRIO_MIN) ? errno : 0;
	if (npriority == sizeof(priority)/sizeof(priority[0])) return;
	size_t i = npriority++;
	priority[i].name = name;
	priority[i].pid = pid ? pid : getpid();
	priority[i].error = error;
	errno = 0;
	priority[i].nice = getpriority(PRIO_PROCESS, pid);
	priority[i].read_error = errno;
}

static void priorities(int qos)
{
	begin(1536);
	append("user-interactive rc=%d qos=%u\n", qos, (unsigned)qos_class_self());
	for (size_t i = 0; i < npriority; ++i)
		append("%s pid=%d setpriority=%d nice=%d errno=%d\n", priority[i].name,
		    priority[i].pid, priority[i].error, priority[i].nice, priority[i].read_error);
	end("priority", 0);
}

static void poll_if_due(void)
{
	if (uptime_ms() >= next_poll) poll_all(0);
}

/* -w0 can produce very long data properties. Keep object headers, selected
 * property lines and diagnostics, even across pipe boundaries. */
struct registry {
	char line[513];
	size_t len, total, kept;
	int long_line;
};

static void registry_line(struct registry *r)
{
	static const char *const keys[] = { "<class ", "+-o ", "IOClass", "IOProviderClass",
	    "IOUserClient", "CFBundleIdentifier", "Metal", "Accel", "GPU", "IOFB", "IOMFB",
	    "Framebuffer", "Display", "IOSurface", "vendor-id", "device-id", "ioreg:" };
	r->line[r->len] = 0;
	r->total++;
	for (size_t i = 0; i < sizeof(keys)/sizeof(*keys); i++) {
		if (!strcasestr(r->line, keys[i])) continue;
		r->kept++;
		append("%s%s\n", r->line, r->long_line ? "..." : "");
		if (r->long_line) clipped = 1;
		break;
	}
	r->len = r->long_line = 0;
}

static void registry_feed(struct registry *r, const char *buf, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		if (buf[i] == '\n') registry_line(r);
		else if (r->len < sizeof(r->line)-1) r->line[r->len++] = buf[i] ? buf[i] : '?';
		else r->long_line = 1;
	}
}

enum capture { HEAD, TAIL, REGISTRY };

/* Fixed absolute argv, no interpreter. Merge stdout and stderr, drain even
 * after clipping. Keep the tail for log show (newest events), head otherwise.
 * No blocking waitpid or blocking reads. Never signal an already reaped PID. */
static void command(const char *name, size_t cap, int seconds, enum capture mode, char *const argv[])
{
	int fd[2], status = 0, rc;
	struct registry reg = { 0 };
	pid_t pid;
	posix_spawn_file_actions_t actions;
	char *const env[] = { "PATH=/usr/bin:/bin:/usr/sbin:/sbin", "LC_ALL=C", "HOME=/var/root", NULL };
	begin(cap);
	if (started >= STOP_MS) {
		end(name, 124);
		return;
	}
	if (pipe(fd) != 0) {
		end(name, -errno);
		return;
	}
	rc = posix_spawn_file_actions_init(&actions);
	if (!rc) {
		if (fcntl(fd[0], F_SETFL, O_NONBLOCK) < 0) rc = errno;
		if (!rc) rc = posix_spawn_file_actions_addclose(&actions, fd[0]);
		if (!rc) rc = posix_spawn_file_actions_adddup2(&actions, fd[1], STDOUT_FILENO);
		if (!rc) rc = posix_spawn_file_actions_adddup2(&actions, fd[1], STDERR_FILENO);
		if (!rc) rc = posix_spawn_file_actions_addclose(&actions, fd[1]);
		/* Never inherit a pipe opened concurrently by run_loop. */
		posix_spawnattr_t attr;
		if (!rc && !(rc = posix_spawnattr_init(&attr))) {
			rc = posix_spawnattr_setflags(&attr, POSIX_SPAWN_CLOEXEC_DEFAULT);
			if (!rc) rc = posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
			if (!rc) rc = posix_spawn(&pid, argv[0], &actions, &attr, argv, env);
			posix_spawnattr_destroy(&attr);
		}
		posix_spawn_file_actions_destroy(&actions);
	}
	close(fd[1]);
	if (rc) {
		close(fd[0]);
		end(name, -rc);
		return;
	}
	boost(name, pid);
	uint64_t until = started + 1000 * seconds;
	if (until > STOP_MS) until = STOP_MS;
	int done = 0, eof = 0;
	while (!done || !eof) {
		poll_if_due();
		if (uptime_ms() >= until) {
			rc = 124;
			clipped = 1;
			break;
		}
		char buf[2048];
		ssize_t n = eof ? 0 : read(fd[0], buf, sizeof(buf));
		if (n > 0) {
			if (mode == REGISTRY) {
				registry_feed(&reg, buf, n);
				continue;
			}
			if ((size_t)n > limit - used) {
				clipped = 1;
				if (mode == TAIL) { /* log cap >= sizeof(buf) */
					memmove(output, output + (used + n - limit), limit - n);
					used = limit - n;
				} else {
					n = limit - used;
				}
			}
			memcpy(output + used, buf, n);
			used += n;
			continue;
		}
		if (n == 0) eof = 1;
		else if (errno != EAGAIN && errno != EINTR) {
			rc = -errno;
			break;
		}
		if (!done) {
			pid_t result = waitpid(pid, &status, WNOHANG);
			if (result < 0 && errno != EINTR) {
				rc = -errno;
				done = 1;
				break;
			}
			done = result == pid;
			if (done) rc = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
		}
		if (!done || !eof) {
			struct pollfd p = { .fd = fd[0], .events = POLLIN };
			if (eof) usleep(50000);
			else (void)poll(&p, 1, 100);
		}
	}
	close(fd[0]);
	if (!done) {
		(void)kill(pid, SIGKILL);
		uint64_t grace = uptime_ms() + 1000;
		while (uptime_ms() < grace) {
			pid_t result = waitpid(pid, NULL, WNOHANG);
			if (result == pid || (result < 0 && errno != EINTR)) break;
			usleep(50000);
		}
	}
	if (mode == REGISTRY) {
		if (reg.len) registry_line(&reg);
		append("ioreg lines=%zu matched=%zu\n", reg.total, reg.kept);
	}
	end(name, rc);
}

static uint64_t earlier(uint64_t a, uint64_t b) { return a < b ? a : b; }

static void sleep_to(uint64_t wake)
{
	uint64_t now = uptime_ms();
	if (now >= wake) return;
	uint64_t ms = wake - now;
	struct timespec ts = { .tv_sec = ms / 1000, .tv_nsec = (ms % 1000) * 1000000 };
	(void)nanosleep(&ts, NULL);
}

static void wait_reports(uint64_t until, int count)
{
	while (reports < count && uptime_ms() < until) {
		poll_if_due();
		sleep_to(earlier(until, next_poll));
		if (uptime_ms() < STOP_MS) scan_reports(0);
	}
}

/* Prefer the middle of a new 30 s wait, even if a previous instance is
 * already old when launchd runs us. Refresh on the target wake to catch
 * replacements. ps_start is process birth (a proxy for exec), in Mach ticks. */
static void sample_ws(void)
{
	uint64_t until = earlier(uptime_ms() + 50000, 430000);
	for (;;) {
		poll_all(0);
		uint64_t now = uptime_ms(), wake = earlier(next_poll, until);
		uint64_t target = ws_start_ms + 15000;
		int ready = ws_pid && ws_start_ms && now >= target && now <= target + 5000;
		if (ready || now >= until) {
			begin(256);
			append("WindowServer pid=%d start=%llums age=%llums fallback=%d\n", ws_pid,
			    ws_pid ? ws_start_ms : 0, ws_pid ? delta(now, ws_start_ms) : 0, !ready);
			end("target", 0);
			break;
		}
		if (ws_pid && target > now) wake = earlier(wake, target);
		if (wake > now + 2000) scan_reports(0);
		sleep_to(wake);
	}
	command("sample-WindowServer", 16*KIB, 35, HEAD,
	    (char *[]){"/usr/bin/sample", "WindowServer", "3", NULL});
}

/* Probe from fresh processes. Avoid loading graphics frameworks in the
 * monitor itself, whose reset and IPS duties must survive a blocked client.
 * Retain counts and API status only. All returned objects die with the child. */
static int graphics_client(int metal)
{
	dprintf(1, "graphics client pid=%d start=%llums\n", getpid(), uptime_ms());
	void *cf = dlopen("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation", RTLD_NOW);
	long (*count)(const void *) = cf ? dlsym(cf, "CFArrayGetCount") : NULL;
	if (!count) return 2;
	if (metal) {
		void *mtl = dlopen("/System/Library/Frameworks/Metal.framework/Metal", RTLD_NOW);
		const void *(*devices)(void) = mtl ? dlsym(mtl, "MTLCopyAllDevices") : NULL;
		if (!devices) return 3;
		const void *list = devices();
		dprintf(1, "MTLCopyAllDevices count=%ld\n", list ? count(list) : -1L);
		return list ? 0 : 4;
	}
	void *cg = dlopen("/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics", RTLD_NOW);
	int32_t (*displays)(uint32_t, uint32_t *, uint32_t *) = cg ? dlsym(cg, "CGGetActiveDisplayList") : NULL;
	const void *(*windows)(uint32_t, uint32_t) = cg ? dlsym(cg, "CGWindowListCopyWindowInfo") : NULL;
	if (!displays || !windows) return 5;
	uint32_t ids[8], n = 0;
	int32_t err = displays(8, ids, &n);
	dprintf(1, "CGGetActiveDisplayList status=%d count=%u t=%llums\n", err, n, uptime_ms());
	const void *list = windows(1, 0); /* kCGWindowListOptionOnScreenOnly, kCGNullWindowID */
	dprintf(1, "CGWindowListCopyWindowInfo count=%ld t=%llums\n", list ? count(list) : -1L, uptime_ms());
	return err || !list ? 6 : 0;
}

static void probes(void)
{
	command("metal-devices", 512, 12, HEAD,
	    (char *[]){"/private/var/ngpu/bin/pong-health", "--metal-devices", NULL});
	command("ws-query", 512, 12, HEAD,
	    (char *[]){"/private/var/ngpu/bin/pong-health", "--ws-query", NULL});
	if (uptime_ms() < STOP_MS) scan_reports(0);
	command("accelerator", 8*KIB, 30, REGISTRY,
	    (char *[]){"/usr/sbin/ioreg", "-w0", "-r", "-c", "IOAccelerator", "-l", "-d", "2", NULL});
	command("framebuffer", 8*KIB, 30, REGISTRY,
	    (char *[]){"/usr/sbin/ioreg", "-w0", "-r", "-c", "IOMobileFramebuffer", "-l", "-d", "2", NULL});
	command("log-ws", 14*KIB, 40, TAIL,
	    (char *[]){"/usr/bin/log", "show", "--last", "3m", "--style", "compact", "--info", "--predicate",
	    "process == \"WindowServer\" AND (eventMessage CONTAINS[c] \"Metal\" OR "
	    "eventMessage CONTAINS[c] \"compositor\" OR eventMessage CONTAINS[c] \"display\")", NULL});
	/* Retain v4's other queries only if there is still a full ps slot.
	 * Numeric uid avoids a directory-service lookup per process. */
	if (uptime_ms() + 65000 <= STOP_MS)
		command("display", 2*KIB, 30, HEAD,
		    (char *[]){"/usr/sbin/ioreg", "-w0", "-p", "IOService", "-c", "IODisplay", "-r", NULL});
	if (uptime_ms() + 65000 <= STOP_MS)
		command("job-ws", 2560, 30, HEAD,
		    (char *[]){"/bin/launchctl", "print", "system/com.apple.WindowServer", NULL});
	if (uptime_ms() + 65000 <= STOP_MS)
		command("job-audio", 2560, 30, HEAD,
		    (char *[]){"/bin/launchctl", "print", "system/com.apple.audiomxd", NULL});
	command("ps", 16*KIB, 30, HEAD,
	    (char *[]){"/bin/ps", "-axo", "pid,ppid,uid,stat,time,wchan,comm", NULL});
}

static int flush_archive(void)
{
	int fd = open("/dev/console", O_WRONLY | O_NOCTTY | O_CLOEXEC | O_NONBLOCK);
	if (fd < 0) return errno;
	uint64_t until = uptime_ms() + 10000;
	int rc = 0;
	for (size_t i = 0; i < archived;) {
		if (uptime_ms() >= until) {
			rc = ETIMEDOUT;
			break;
		}
		size_t n = archived - i;
		ssize_t done = write(fd, archive + i, n > 1024 ? 1024 : n);
		if (done > 0) i += done;
		else if (done < 0 && (errno == EAGAIN || errno == EINTR)) usleep(10000);
		else {
			rc = done < 0 ? errno : EIO;
			break;
		}
	}
	close(fd);
	return rc;
}

#include "pong-run.h"

/* PID 1 is created before the launchd exec. Use wall time against its
 * timestamped hello for the exec-relative measurement, age as an upper bound. */
static void early_notice(void)
{
	int fd = open("/dev/console", O_WRONLY | O_NOCTTY | O_CLOEXEC | O_NONBLOCK);
	if (fd < 0) return;
	struct rusage_info_v4 ri;
	long long age = -1;
	if (!proc_pid_rusage(1, RUSAGE_INFO_V4, (rusage_info_t *)&ri) && ri.ri_proc_start_abstime) {
		uint64_t now = mach_absolute_time();
		if (now >= ri.ri_proc_start_abstime) age = ticks_to_ms(now - ri.ri_proc_start_abstime);
	}
	struct timespec ts = {0};
	(void)clock_gettime(CLOCK_REALTIME, &ts);
	char line[192];
	int n = snprintf(line, sizeof(line),
	    "\npong-health: early pid=%d ppid=%d euid=%u up_ms=%llu pid1_age_ms=%lld wall=%lld.%06ld\n",
	    getpid(), getppid(), geteuid(), uptime_ms(), age, (long long)ts.tv_sec, ts.tv_nsec / 1000);
	if (n > 0 && (size_t)n < sizeof(line)) (void)run_write(fd, line, n, uptime_ms() + 500);
	close(fd);
}

int main(int argc, char **argv)
{
	if (argc == 2 && !strcmp(argv[1], "--metal-devices")) return graphics_client(1);
	if (argc == 2 && !strcmp(argv[1], "--ws-query")) return graphics_client(0);
	if (argc != 1) return 1;
	uint64_t w[WORDS], groups[2][12] = { { 0 } };
	int first_error = 0;
	if (mach_timebase_info(&tb) != KERN_SUCCESS || tb.denom == 0) {
		tb.numer = tb.denom = 1;
	}
	early_notice();
	boost("pong-health", 0);
	int qos = pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
	pthread_t runner;
	int runner_error = pthread_create(&runner, NULL, run_loop, NULL);
	keep_first(&first_error, runner_error);
	sample(w, 0);
	keep_first(&first_error, report(w));
	poll_all(1);
	uint64_t start = uptime_ms();
	/* On probe1 the directory was empty at 285 s, readable by 329 s.
	 * Cap the initial wait to leave room for the sample and main commands. */
	scan_reports(1);
	wait_reports(earlier(start + 45000, 330000), 1);
	sample_ws();
	if (uptime_ms() < STOP_MS) scan_reports(0);
	poll_all(0);
	sample(w, 1);
	keep_first(&first_error, report(w));
	uint64_t mid = uptime_ms();
	interval_end(w, 1, groups[0], mid - start);
	keep_first(&first_error, report(w));

	probes();
	if (reports < 2 && uptime_ms() < STOP_MS) {
		scan_reports(1);
		wait_reports(450000, 2);
	}
	priorities(qos);
	keep_first(&first_error, flush_archive());
	poll_all(0);
	sample(w, 2);
	keep_first(&first_error, report(w));
	interval_end(w, 2, groups[1], uptime_ms() - mid);
	keep_first(&first_error, report(w));
	memset(w, 0, sizeof(w));
	w[W_MAGIC] = MAGIC;
	w[W_UPTIME_MS] = uptime_ms();
	w[W_INDEX] = 3 | (2ULL << 8);
	w[W_MISSING] = 2;
	memcpy(&w[4], groups, sizeof(groups));
	keep_first(&first_error, report(w));

	uint32_t magic = 0x504f4e47u;
	if (sysctlbyname("kern.pong_reset_now", NULL, NULL, &magic, sizeof(magic))) {
		keep_first(&first_error, errno);
	}
	/* The watchdog defers this request while the USB host is active. */
	if (!runner_error) (void)pthread_join(runner, NULL);
	return first_error;
}
