/*
 * Our policy in Apple's Edge scheduler (osfmk/kern/sched_clutch.c): which cores a thread prefers, where it may go when they are full, who gets
 * the Cortex-X2, and what the switches kern.pong_edge_* change. The code is the kernel's, the threads and cores around it are made up:
 * CPU 0-3 Cortex-A510 (pset 0, type E), 4-6 Cortex-A710 and 7 Cortex-X2 (pset 1, type P). Apple's migration code itself is not tested here.
 */
#include <assert.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

typedef uint32_t sched_bucket_t; enum { TH_BUCKET_FIXPRI, TH_BUCKET_SHARE_FG, TH_BUCKET_SHARE_IN, TH_BUCKET_SHARE_DF, TH_BUCKET_SHARE_UT, TH_BUCKET_SHARE_BG, TH_BUCKET_SCHED_MAX };
typedef uint32_t pset_id_t; typedef uint64_t cpumap_t; typedef int spl_t, sched_options_t;
typedef enum { PSET_AMP_E, PSET_AMP_P } pset_type_t;
enum { PROCESSOR_OFF_LINE, PROCESSOR_IDLE, PROCESSOR_RUNNING, PROCESSOR_PENDING_OFFLINE, STATES };
enum { MAX_CPUS = 8, MAX_PSETS = 2, BASEPRI_RTQUEUES = 97, SCHED_REBALANCE = 1 };
#define SCHED_TEST_HARNESS 0
struct recount_usage { int unused; };
typedef struct processor_set { pset_id_t pset_id; pset_type_t pset_type; cpumap_t cpu_bitmask, recommended_bitmask, cpu_state_map[STATES]; } *processor_set_t;
typedef struct processor { int cpu_id, state; bool is_recommended; uint64_t pr_recount; processor_set_t processor_set; } *processor_t;
typedef struct thread { uint64_t thread_id; int sched_pri; sched_bucket_t th_sched_bucket; uint32_t cpu_usage, cpu_delta; processor_t bound_processor; struct task *task; } *thread_t;
typedef struct task { struct thread *threads; } *task_t;
#define PROCESSOR_SET_NULL ((processor_set_t)0)
#define PROCESSOR_NULL ((processor_t)0)
typedef struct { uint32_t sce_migration_weight; bool sce_migration_allowed, sce_steal_allowed; } sched_clutch_edge;

static struct processor_set psets[2]; static struct processor cpus[8]; static struct task kernel, windows; static struct thread me;
static processor_set_t pset_array[2] = {&psets[0], &psets[1]}, sched_boot_pset = &psets[0]; static processor_t processor_array[MAX_CPUS];
static unsigned sched_num_psets = 2; static uint32_t sched_tick_interval = 1000; static task_t kernel_task = &kernel; static const char *sched_string = "edge";
static processor_t current_processor(void) { return &cpus[2]; }
static thread_t current_thread(void) { return &me; }
static task_t current_task(void) { return &windows; }
static task_t get_threadtask(thread_t t) { return t->task; }
static unsigned ml_get_cpu_count(void) { return 8; }
static int binds; static void thread_bind(processor_t p) { me.bound_processor = p; binds++; }
static void recount_processor_usage(uint64_t *r, struct recount_usage *u, uint64_t *idle) { (void)u; *idle = *r; }
static bool bit_test(uint64_t map, int bit) { return map >> bit & 1; }
static int lsb_first(uint64_t map) { return __builtin_ctzll(map); }
static int splsched(void) { return 0; }
#define splx(s) ((void)(s))
#define task_lock(t) ((void)(t))
#define task_unlock(t) ((void)(t))
#define queue_empty(q) (*(q) == NULL)
#define queue_first(q) (*(q))
#define pset_assert_locked(p) ((void)(p))
#define BIT(n) (1ull << (n))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define NSEC_PER_USEC 1000ull
#define relaxed memory_order_relaxed
#define acquire memory_order_acquire
#define release memory_order_release
#define os_atomic_load(p, order) atomic_load_explicit(p, order)
#define os_atomic_store(p, value, order) atomic_store_explicit(p, value, order)
#define os_atomic_inc(p, order) atomic_fetch_add_explicit(p, 1, order)
#define absolutetime_to_nanoseconds(t, out) (*(out) = (t))
static size_t scnprintf(char *s, size_t n, const char *f, ...) { va_list a; va_start(a, f); int r = vsnprintf(s, n, f, a); va_end(a); return (size_t)r < n ? (size_t)r : n ? n - 1 : 0; }
static sched_clutch_edge edges[2][2][TH_BUCKET_SCHED_MAX]; static int written;
static void sched_edge_matrix_set(sched_clutch_edge *m, bool *changed, uint64_t flags, uint64_t n)
{
	assert(flags == 0 && n == 2);
	for (int i = 0; i < 2 * 2 * TH_BUCKET_SCHED_MAX; i++) if (changed[i]) { edges[i / 12][i / 6 % 2][i % 6] = m[i]; written++; }
}
static sched_clutch_edge sched_edge_config_get(pset_id_t a, pset_id_t b, sched_bucket_t bucket) { return edges[a][b][bucket]; }
static unsigned sched_edge_pset_load_metric(processor_set_t p, sched_bucket_t b) { return p->pset_id * 10 + b; }
static pset_id_t given[TH_BUCKET_SCHED_MAX]; static int given_count;
static void pong_edge_thread_groups_prefer(pset_id_t p[TH_BUCKET_SCHED_MAX]) { memcpy(given, p, sizeof given); given_count++; }
#include "controls.inc"
#include "policy.inc"
#include "switches.inc"

static void idle(cpumap_t map) { psets[1].cpu_state_map[PROCESSOR_IDLE] = map; }
static bool weighted(sched_clutch_edge e) { return e.sce_migration_weight == 64 && e.sce_migration_allowed && e.sce_steal_allowed; }
static bool closed(sched_clutch_edge e) { return !e.sce_migration_weight && !e.sce_migration_allowed && !e.sce_steal_allowed; }

int main(void)
{
	for (int i = 0; i < 8; i++) { cpus[i] = (struct processor){.cpu_id = i, .state = PROCESSOR_RUNNING, .is_recommended = true, .pr_recount = 100u + (unsigned)i, .processor_set = &psets[i > 3]}; processor_array[i] = &cpus[i]; }
	psets[0] = (struct processor_set){.pset_id = 0, .pset_type = PSET_AMP_E, .cpu_bitmask = 0x0f, .recommended_bitmask = 0xff};
	psets[1] = (struct processor_set){.pset_id = 1, .pset_type = PSET_AMP_P, .cpu_bitmask = 0xf0, .recommended_bitmask = 0xff};

	/* Preferred cores: background on the A510s, everything else on the P cores; the boot pset while there is only one kind. */
	for (sched_bucket_t b = 0; b < TH_BUCKET_SCHED_MAX; b++) assert(pong_edge_default_pset(b) == (b != TH_BUCKET_SHARE_BG));
	psets[0].pset_type = PSET_AMP_P; sched_num_psets = 1; assert(pong_edge_default_pset(TH_BUCKET_SHARE_BG) == 0); sched_num_psets = 2; psets[0].pset_type = PSET_AMP_E;

	/* The switches: nothing before the scheduler is up, then exactly the edges between the two kinds. */
	assert(!pong_edge_control(PONG_EDGE_CONTROL_SPILL, 0) && pong_edge_spill == 1 && !written);
	atomic_store(&pong_edge_ready, true);
	assert(pong_edge_control(PONG_EDGE_CONTROL_SPILL, 1) && written == 12);
	for (sched_bucket_t b = 0; b < TH_BUCKET_SCHED_MAX; b++) {
		assert(weighted(edges[1][0][b]));
		if (b != TH_BUCKET_SHARE_BG) assert(weighted(edges[0][1][b]));
		else assert(!edges[0][1][b].sce_migration_allowed && edges[0][1][b].sce_steal_allowed);
	}
	assert(pong_edge_control(PONG_EDGE_CONTROL_SPILL, 0)); for (int b = 0; b < 6; b++) assert(closed(edges[1][0][b]) && !closed(edges[0][1][b]));
	assert(pong_edge_control(PONG_EDGE_CONTROL_OVERFLOW, 0)); for (int b = 0; b < 6; b++) assert(closed(edges[0][1][b]));
	assert(pong_edge_control(PONG_EDGE_CONTROL_SPILL, 7) && pong_edge_spill == 1 && pong_edge_control(PONG_EDGE_CONTROL_OVERFLOW, 1));
	assert(!pong_edge_control(PONG_EDGE_CONTROL_BUCKETS, 0x40) && !pong_edge_control(3, 0) && !given_count);
	assert(pong_edge_control(PONG_EDGE_CONTROL_BUCKETS, 0x30) && given_count == 1);
	for (sched_bucket_t b = 0; b < TH_BUCKET_SCHED_MAX; b++) assert(given[b] == (b < TH_BUCKET_SHARE_UT));
	assert(pong_edge_control(PONG_EDGE_CONTROL_BUCKETS, 0x20));
	sched_num_psets = 1; assert(!pong_edge_control(PONG_EDGE_CONTROL_SPILL, 1)); sched_num_psets = 2;

	/* Who asks for the X2: 45 percent of a core and more, user interface only, never the kernel's or realtime threads. */
	struct task app = {0}; struct thread t = {.thread_id = 9, .sched_pri = 47, .th_sched_bucket = TH_BUCKET_SHARE_FG, .task = &app};
	t.cpu_usage = 700; t.cpu_delta = 49; assert(!pong_edge_thread_wants_prime(&t)); t.cpu_delta = 50; assert(pong_edge_thread_wants_prime(&t));
	t.th_sched_bucket = TH_BUCKET_SHARE_DF; assert(!pong_edge_thread_wants_prime(&t)); pong_edge_prime = 2; assert(pong_edge_thread_wants_prime(&t));
	t.th_sched_bucket = TH_BUCKET_SHARE_UT; assert(!pong_edge_thread_wants_prime(&t)); pong_edge_prime = 1; t.th_sched_bucket = TH_BUCKET_SHARE_FG;
	t.task = &kernel; assert(!pong_edge_thread_wants_prime(&t)); t.task = &app;
	t.sched_pri = BASEPRI_RTQUEUES; assert(!pong_edge_thread_wants_prime(&t)); t.sched_pri = 47;
	pong_edge_prime = 0; assert(!pong_edge_thread_wants_prime(&t)); pong_edge_prime = 1;

	/* The hint: a heavy thread gets the idle X2, a light one leaves it if another P core idles. */
	struct thread light = t; light.cpu_usage = light.cpu_delta = 0;
	idle(0xf0); assert(pong_edge_prime_hint(&psets[1], &cpus[5], &t, 0) == &cpus[7] && pong_edge_prime_hint(&psets[1], PROCESSOR_NULL, &t, SCHED_REBALANCE) == &cpus[7]);
	assert(pong_edge_prime_hint(&psets[1], &cpus[7], &light, 0) == PROCESSOR_NULL && pong_edge_prime_hint(&psets[1], &cpus[5], &light, 0) == &cpus[5]);
	idle(0x80); assert(pong_edge_prime_hint(&psets[1], &cpus[7], &light, 0) == &cpus[7]);
	idle(0x70); assert(pong_edge_prime_hint(&psets[1], &cpus[5], &t, 0) == &cpus[5]);
	idle(0xf0); psets[1].recommended_bitmask = 0x7f; assert(pong_edge_prime_hint(&psets[1], &cpus[5], &t, 0) == &cpus[5]); psets[1].recommended_bitmask = 0xff;
	assert(pong_edge_prime_hint(&psets[0], &cpus[1], &t, 0) == &cpus[1]);
	pong_edge_prime_cpu = 99; assert(pong_edge_prime_hint(&psets[1], &cpus[5], &t, 0) == &cpus[5]); pong_edge_prime_cpu = -1; assert(!pong_edge_prime_idle_map(&psets[1])); pong_edge_prime_cpu = 7;

	/* WindowServer's main thread: bound to the X2 from its next frame on, and let go when the switch or the core goes away. */
	me = (struct thread){.thread_id = 42, .sched_pri = 79, .task = &windows}; windows.threads = &me;
	pong_edge_prime_self(); assert(!me.bound_processor && pong_edge_frames == 1);
	pong_edge_prime_current_task(); assert(pong_edge_prime_tid == 42);
	pong_edge_prime_self(); pong_edge_prime_self(); assert(me.bound_processor == &cpus[7] && binds == 1 && pong_edge_frames == 3);
	cpus[7].is_recommended = false; pong_edge_prime_self(); assert(!me.bound_processor); cpus[7].is_recommended = true;
	pong_edge_prime_self(); cpus[7].state = PROCESSOR_OFF_LINE; pong_edge_prime_self(); assert(!me.bound_processor); cpus[7].state = PROCESSOR_IDLE;
	pong_edge_prime_self(); pong_edge_prime_main = 0; pong_edge_prime_self(); assert(!me.bound_processor); pong_edge_prime_main = 2;
	pong_edge_prime_self(); me.thread_id = 43; pong_edge_prime_self(); assert(me.bound_processor == &cpus[7]);      /* another thread is left alone */

	assert(pong_cpu_idle_mach(6) == 106 && pong_cpu_idle_mach(8) == 0 && pong_cpu_idle_mach(-1) == 0);

	/* The report never leaves its buffer, however small. */
	static char text[8192 + 1]; size_t full = 0;
	for (size_t size = 8192; size > 0; size = size > 700 ? size - 509 : size - 1) {
		memset(text, 1, sizeof text); const size_t n = pong_edge_report(text, size);
		assert(n < size && strlen(text) == n && text[size] == 1); if (!full) full = n;
	}
	pong_edge_report(text, 8192); assert(full < 8191 && strstr(text, "psets=2 ready=1 buckets_on_e=0x20") && strstr(text, "prime_quantum=1 prime_kept_free=1 prime_tid=0x2a"));
	printf("preferred cores, edges, switches, the X2 and the report (%zu bytes) as intended\n", full);
}
