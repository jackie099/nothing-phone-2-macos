/*
 * dispatch_sync on nested queues against EVFILT_WORKLOOP (bsd/kern/kern_event.c): the calls macOS 27's libdispatch makes, in the order that matters.
 * An inner queue targets an outer one, the workloop. Thread T holds the inner queue and is on its way to the outer one; thread W wants the inner
 * queue too and, before it sleeps, tells the kernel with fflags 0x388 (0x200 = the word is an inner queue's) that T holds it.
 *
 *  - Apple's macOS 26 source takes 0x388 for a wake-up: T comes back from its wait as a second owner, or never waits at all.
 *  - UniXNU's kqueue-wl-discover-only.patch (4a9aab7) ignores it where T already waits and else records T as a tentative owner of the workloop. Here is
 *    where that hangs ("a block sent to the outer queue"):
 *     1. W finds the outer queue idle (_dispatch_event_loop_wait_for_ownership then sends 0x388 and NOTE_WL_SYNC_WAIT).
 *     2. Another thread sends a block to the outer queue: 0x111, a thread request, no worker bound yet.
 *     3. W's call arrives: no owner, no worker, so T becomes the owner, although it does not hold the outer queue.
 *     4. T arrives behind the block: 0x111 of the same class and NOTE_WL_SYNC_WAIT. The class does not change, so filt_wlupdate leaves before the line
 *        that would end the tentative ownership.
 *     5. The worker comes. filt_wlprocess and kqworkloop_end_processing give nothing to a worker while there is an owner, and no other worker is asked
 *        for. The block, T and W wait for ever, unless a call of a higher class comes by.
 *  - Ours answers 0x388 with ESTALE, which its sender always allows. What is lost: until T itself arrives, W does not lend it its priority.
 *
 * The filter and the thread request logic are Apple's code with our change; queues, threads, turnstile and the pool of workers are made up here.
 */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/queue.h>

/* ---- the kernel around it ---- */
typedef uint64_t user_addr_t;
typedef uint32_t mach_port_name_t;
typedef uint8_t kq_index_t, thread_qos_t;
typedef uint16_t kq_state_t;
typedef int boolean_t, turnstile_update_flags_t;
typedef void *turnstile_inheritor_t;
struct uthread { int uu_kqueue_override; void *uu_kqr_bound; };
typedef struct thread { const char *name; mach_port_name_t port; int refs, overrides; bool asleep; struct uthread ut; } *thread_t;
struct turnstile { int ts_waitq; turnstile_inheritor_t inheritor; };
struct kevent_qos_s { uint64_t ident; int16_t filter; uint16_t flags; int32_t qos; uint64_t udata; uint32_t fflags, xflags; int64_t data; uint64_t ext[4]; };
struct knote {
	TAILQ_ENTRY(knote) kn_tqe;
	uint64_t kn_id, kn_udata, kn_ext[4];
	uint32_t kn_sfflags, kn_fflags;
	int64_t kn_sdata;
	int32_t kn_qos;
	uint16_t kn_flags;
	thread_t kn_thread;
	bool used, queued;
};
TAILQ_HEAD(kqtailq, knote);
enum { WORKQ_TR_STATE_IDLE, WORKQ_TR_STATE_QUEUED = 2, WORKQ_TR_STATE_BINDING = 4, WORKQ_TR_STATE_BOUND };
typedef struct { kq_index_t tr_kq_qos_index, tr_kq_override_index, tr_qos; uint8_t tr_state; uint32_t tr_flags; thread_t tr_thread; } *workq_threadreq_t;
struct kqueue { kq_state_t kq_state; };
struct kqworkloop {
	struct kqueue kqwl_kqueue;
	struct kqtailq kqwl_queue[6], kqwl_suppressed;
	__typeof__(*(workq_threadreq_t)0) kqwl_request;
	int kqwl_statelock, kqwl_count;
	thread_t kqwl_owner;
	kq_index_t kqwl_wakeup_qos;
	struct turnstile *kqwl_turnstile;
	uint64_t kqwl_dynamicid;
	void *kqwl_p;
};
#define kqwl_state kqwl_kqueue.kq_state
enum { KQ_SLEEP = 2, KQ_WORKLOOP = 0x80, KQ_PROCESSING = 0x100, KQ_R2K_ARMED = 0x8000, KQWL_NBUCKETS = 6 };
enum { KQWL_UTQ_NONE, KQWL_UTQ_UPDATE_WAKEUP_QOS, KQWL_UTQ_RECOMPUTE_WAKEUP_QOS, KQWL_UTQ_UNBINDING, KQWL_UTQ_PARKING, KQWL_UTQ_UPDATE_WAKEUP_OVERRIDE,
	KQWL_UTQ_RESET_WAKEUP_OVERRIDE, KQWL_UTQ_SET_QOS_INDEX, KQWL_UTQ_REDRIVE_EVENTS };
enum { NOTE_WL_THREAD_REQUEST = 1, NOTE_WL_SYNC_WAIT = 4, NOTE_WL_SYNC_WAKE = 8, NOTE_WL_UPDATE_QOS = 0x10, NOTE_WL_END_OWNERSHIP = 0x20,
	NOTE_WL_DISCOVER_OWNER = 0x80, NOTE_WL_IGNORE_ESTALE = 0x100, NOTE_WL_UPDATES_MASK = 0x1f0 };
#define NOTE_WL_SYNC_IPC      0x80000000u
#define NOTE_WL_COMMANDS_MASK 0x8000000fu
enum { EV_EXTIDX_WL_ADDR = 1, EV_EXTIDX_WL_MASK, EV_EXTIDX_WL_VALUE };
enum { EV_ADD = 1, EV_DELETE = 2, EV_ENABLE = 4, EV_DISABLE = 8, EV_CLEAR = 0x20, EV_ERROR = 0x4000 };
enum { FILTER_ACTIVE = 1, FILTER_REGISTER_WAIT = 2, FILTER_UPDATE_REQ_QOS = 4, FILTER_THREADREQ_NODEFEER = 0x80 };
enum { TURNSTILE_INHERITOR_THREAD = 1, TURNSTILE_IMMEDIATE_UPDATE = 2, TURNSTILE_DELAYED_UPDATE = 4, TURNSTILE_INTERLOCK_NOT_HELD = 0 };
enum { WORKQ_TR_FLAG_PERMANENT_BIND = 1, WORKQ_THREADREQ_NONE = 0, WORKQ_THREADREQ_ATTEMPT_REBIND = 1, KEVENT_FLAG_PARKING = 1, KQWL_OVERRIDE_DROP_DELAYED = 1 };
#define THREAD_NULL                    ((thread_t)0)
#define TURNSTILE_NULL                 ((struct turnstile *)0)
#define TURNSTILE_INHERITOR_NULL       NULL
#define THREAD_QOS_UNSPECIFIED         0
#define THREAD_AWAKENED                0
#define PORT_INTRANS_THREAD_IN_CURRENT_TASK 0
#define MACH_PORT_NULL                 0
#define panic(...)                     (fprintf(stderr, __VA_ARGS__), abort())
#define CAST_USER_ADDR_T(x)            ((user_addr_t)(x))
#define __result_use_check
#define __improbable(x)                (x)
#define OS_FALLTHROUGH                 __attribute__((fallthrough))
#define SECURITY_READ_ONLY_EARLY(x)    x
#define KDBG_DEBUG(...)                ((void)0)
#define TRUE                           1
#define FALSE                          0
static struct thread *current;
static int locks, preemption;
static thread_t current_thread(void) { return current; }
static struct uthread *get_bsdthread_info(thread_t t) { return &t->ut; }
static void lck_spin_lock(int *l) { assert(!*l); *l = 1; locks++; }
static void lck_spin_unlock(int *l) { assert(*l); *l = 0; locks--; }
static int kq_locked;
static void kqlock(void *k) { (void)k; assert(!kq_locked); kq_locked = 1; }
static void kqunlock(void *k) { (void)k; assert(kq_locked); kq_locked = 0; }
#define kqlock_held(k) assert(kq_locked)
static void disable_preemption(void) { preemption++; }
static int copyin_atomic64(user_addr_t a, uint64_t *v) { *v = *(uint64_t *)a; return 0; }
static struct thread threads[8];
static mach_port_name_t ipc_entry_name_mask(mach_port_name_t n) { return n | 3; }
static thread_t port_name_to_thread(mach_port_name_t n, int o) { (void)o; for (int i = 0; i < 8; i++) { if (threads[i].port == n) { threads[i].refs++; return &threads[i]; } } return THREAD_NULL; }
static void thread_reference(thread_t t) { t->refs++; }
static void thread_deallocate_safe(thread_t t) { assert(t->refs > 0); t->refs--; }
static void thread_add_kevent_override(thread_t t, int q) { (void)q; t->overrides++; }
static void thread_update_kevent_override(thread_t t, int q) { (void)q; assert(t->overrides > 0); }
static void thread_drop_kevent_override(thread_t t) { assert(t->overrides > 0); t->overrides--; }
#define thread_add_servicer_override    thread_add_kevent_override
#define thread_update_servicer_override thread_update_kevent_override
#define thread_drop_servicer_override   thread_drop_kevent_override
static bool kqr_thread_requested(workq_threadreq_t r) { return r->tr_state != WORKQ_TR_STATE_IDLE; }
static bool kqr_thread_requested_pending(workq_threadreq_t r) { return r->tr_state && r->tr_state < WORKQ_TR_STATE_BINDING; }
static thread_t kqr_thread(workq_threadreq_t r) { return r->tr_state >= WORKQ_TR_STATE_BINDING ? r->tr_thread : THREAD_NULL; }
#define kqr_thread_fast(r) kqr_thread(r)
static bool kqr_thread_permanently_bound(workq_threadreq_t r) { (void)r; return false; }
static int pool;           /* what a waiter pushes on while its request waits for a worker */
static void turnstile_update_inheritor(struct turnstile *ts, void *who, int f) { (void)f; ts->inheritor = who; }
static void turnstile_update_inheritor_complete(struct turnstile *ts, int f) { (void)ts; (void)f; }
static void turnstile_reference(struct turnstile *ts) { (void)ts; }
static void turnstile_deallocate(struct turnstile *ts) { (void)ts; }
static void workq_kern_threadreq_lock(void *p) { (void)p; }
static void workq_kern_threadreq_unlock(void *p) { (void)p; }
static void workq_kern_threadreq_update_inheritor(void *p, workq_threadreq_t r, thread_t owner, struct turnstile *ts, int f) {
	(void)p; (void)r; (void)f; ts->inheritor = owner ? (void *)owner : &pool;
}
static void workq_kern_bound_thread_reset_pri(workq_threadreq_t r, struct uthread *u) { (void)r; (void)u; abort(); }
static void workq_thread_set_max_qos(void *p, workq_threadreq_t r) { (void)p; (void)r; }
static uint64_t knote_filt_wev64(struct knote *kn) { return (uint64_t)kn; }
static void waitq_wakeup64_thread(int *q, uint64_t event, thread_t t, int how) { (void)q; (void)how; if (((struct knote *)event)->kn_thread == t) { t->asleep = false; } }
static struct kqworkloop wl;
static struct turnstile ts0;
static struct kqueue *knote_get_kq(struct knote *kn) { (void)kn; return &wl.kqwl_kqueue; }
static void knote_set_error(struct knote *kn, int e) { kn->kn_flags |= EV_ERROR; kn->kn_sdata = e; }
static void knote_fill_kevent(struct knote *kn, struct kevent_qos_s *kev, int64_t d) { kev->ident = kn->kn_id; kev->data = d; }
static kq_index_t _pthread_priority_thread_qos(int32_t p) { return p >> 8 & 0x3f ? (kq_index_t)__builtin_ctz(p >> 8 & 0x3f) + 1 : 0; }
static void kqueue_threadreq_initiate(struct kqueue *k, workq_threadreq_t r, int q, int f) { (void)k; (void)q; (void)f; assert(!r->tr_state); r->tr_state = WORKQ_TR_STATE_QUEUED; }
static void kqueue_threadreq_modify(struct kqueue *k, workq_threadreq_t r, int q, int f) { (void)k; (void)r; (void)q; (void)f; }
static void kqworkloop_request_fire_r2k_notification(struct kqworkloop *w) { (void)w; }
static kq_index_t kqworkloop_override(struct kqworkloop *w) { return w->kqwl_request.tr_kq_qos_index > w->kqwl_request.tr_kq_override_index ? w->kqwl_request.tr_kq_qos_index : w->kqwl_request.tr_kq_override_index; }
static kq_index_t kqworkloop_acknowledge_events(struct kqworkloop *w) { (void)w; return 0; }
static void kqworkloop_release_live(struct kqworkloop *w) { (void)w; }
static void kqworkloop_unbind_locked(struct kqworkloop *w, thread_t t, int how, int f) { (void)how; (void)f; assert(kqr_thread(&w->kqwl_request) == t); t->ut.uu_kqr_bound = NULL; w->kqwl_request.tr_thread = NULL; w->kqwl_request.tr_state = WORKQ_TR_STATE_IDLE; }
static void kqworkloop_unbind_delayed_override_drop(thread_t t) { if (t->ut.uu_kqueue_override) { t->overrides--; t->ut.uu_kqueue_override = 0; } }
static void knote_activate(struct kqworkloop *w, struct knote *kn, int r);
static void kqworkloop_update_threads_qos(struct kqworkloop *w, int op, kq_index_t qos);
static int kevent_register_wait_prepare(struct knote *kn, struct kevent_qos_s *kev, int rc) {
	(void)kev;
	if (!kn->kn_thread) { kn->kn_thread = current; current->refs++; }
	return FILTER_REGISTER_WAIT | rc;
}

#include "wlupdate.inc"
filt_wlupdate_sync_ipc(struct kqworkloop *w, struct knote *kn, struct kevent_qos_s *kev, int op) { (void)w; (void)kn; (void)kev; (void)op; abort(); }
static int
#include "wlattach.inc"
static int
#include "wltouch.inc"
static void
#include "wlrequest.inc"
static int
#include "wlend.inc"

static void knote_activate(struct kqworkloop *w, struct knote *kn, int r) {
	(void)r;
	const kq_index_t q = _pthread_priority_thread_qos(kn->kn_qos);
	if (kn->queued) return;
	TAILQ_INSERT_TAIL(&w->kqwl_queue[q - 1], kn, kn_tqe); kn->queued = true; w->kqwl_count++;
	if (q <= w->kqwl_wakeup_qos || (w->kqwl_state & KQ_PROCESSING && kqr_thread(&w->kqwl_request) == current)) return;
	kqworkloop_update_threads_qos(w, KQWL_UTQ_UPDATE_WAKEUP_QOS, q);
}
static struct knote knotes[16];
static void drop(struct knote *kn) {
	if (kn->queued) { TAILQ_REMOVE(&wl.kqwl_queue[_pthread_priority_thread_qos(kn->kn_qos) - 1], kn, kn_tqe); wl.kqwl_count--; }
	if (kn->kn_thread) thread_deallocate_safe(kn->kn_thread);
	memset(kn, 0, sizeof *kn);
}
static struct knote *find(uint64_t id) { for (int i = 0; i < 16; i++) { if (knotes[i].used && knotes[i].kn_id == id) return &knotes[i]; } return NULL; }
/* kevent_register(): one event of the current thread. Returns the error libdispatch would see. */
static int event(uint64_t id, int flags, uint32_t fflags, uint64_t *word, uint64_t mask, uint64_t value, int32_t pp) {
	struct kevent_qos_s kev = {.ident = id, .flags = (uint16_t)flags, .qos = pp, .fflags = fflags, .ext = {0, (uint64_t)word, mask, value}};
	struct knote *kn = find(id);
	int r;
	assert(!current->asleep);
	if (!kn) {
		assert(flags & EV_ADD);
		for (kn = knotes; kn->used; kn++) {}
		*kn = (struct knote){.kn_id = id, .kn_sfflags = fflags, .kn_flags = (uint16_t)flags, .kn_qos = pp, .used = true};
		memcpy(kn->kn_ext, kev.ext, sizeof kev.ext);
		r = filt_wlattach(kn, &kev);
		if (kn->kn_flags & EV_ERROR) { const int e = (int)kn->kn_sdata; drop(kn); return e; }
	} else if (flags & EV_DELETE) {
		if (filt_wlallow_drop(kn, &kev)) drop(kn);
		preemption = 0;
		return kev.flags & EV_ERROR ? (int)kev.data : 0;
	} else {
		r = filt_wltouch(kn, &kev);
		if (r & FILTER_UPDATE_REQ_QOS) kn->kn_qos = pp;
	}
	preemption = 0;
	assert(!locks && !kq_locked);
	if (kev.flags & EV_ERROR) return (int)kev.data;
	if (r & FILTER_ACTIVE) { kqlock(&wl); knote_activate(&wl, kn, FILTER_ACTIVE); kqunlock(&wl); }
	if (r & FILTER_REGISTER_WAIT) {
		wl.kqwl_turnstile = &ts0;
		if (filt_wlturnstile_interlock_is_workq(&wl)) workq_kern_threadreq_update_inheritor(NULL, &wl.kqwl_request, wl.kqwl_owner, &ts0, 0);
		else filt_wlupdate_inheritor(&wl, &ts0, 0);
		current->asleep = true;
	}
	return 0;
}
/* The pool gives the request a worker; it fetches its events and parks when there is none. Returns their number, -1: nobody asked for a worker. */
static int worker(thread_t t) {
	int n = 0;
	if (!kqr_thread_requested_pending(&wl.kqwl_request)) return -1;
	current = t; kqlock(&wl);
	wl.kqwl_request.tr_thread = t; wl.kqwl_request.tr_state = WORKQ_TR_STATE_BOUND; t->ut.uu_kqr_bound = &wl.kqwl_request;
	if (t == wl.kqwl_owner) abort();
	if ((t->ut.uu_kqueue_override = wl.kqwl_request.tr_kq_override_index)) t->overrides++;
	if (wl.kqwl_turnstile) filt_wlupdate_inheritor(&wl, wl.kqwl_turnstile, 0);
	do {
		wl.kqwl_state |= KQ_PROCESSING;
		struct knote *kn, *all[16]; int k = 0;
		for (int i = 0; i < KQWL_NBUCKETS; i++) while ((kn = TAILQ_FIRST(&wl.kqwl_queue[i]))) { TAILQ_REMOVE(&wl.kqwl_queue[i], kn, kn_tqe); kn->queued = false; wl.kqwl_count--; all[k++] = kn; }
		for (int i = 0; i < k; i++) { struct kevent_qos_s kev; kqunlock(&wl); n += !!(filt_wlprocess(all[i], &kev) & FILTER_ACTIVE); kqlock(&wl); }
	} while (kqworkloop_end_processing(&wl, KQ_PROCESSING, n ? 0 : KEVENT_FLAG_PARKING) == -1);
	kqunlock(&wl);
	return n;
}

/* ---- libdispatch ---- */
enum { ADD = EV_ADD | EV_DISABLE, END = EV_DELETE | EV_ENABLE, REQUEST = EV_ADD | EV_ENABLE, DEFAULT = 0x8ff, INITIATED = 0x10ff };
#define OWNED(t) (0x6000200000000002ull | ((t)->port & ~3u))
static const uint64_t idle = 0x1ffe2000000000ull, enqueued = 0x60002400000001ull;
static uint64_t outer, inner;
static struct thread *const T = &threads[0], *const W = &threads[1], *const A = &threads[2], *const S = &threads[3];
static int bad;
static void check(bool ok, const char *what) { if (!ok) { printf("FAIL %s\n", what); bad = 1; } }
static void fresh(void) {
	memset(threads, 0, sizeof threads); memset(knotes, 0, sizeof knotes); memset(&wl, 0, sizeof wl); memset(&ts0, 0, sizeof ts0);
	for (int i = 0; i < 8; i++) threads[i].port = 0x1003u + (unsigned)i * 0x100;
	for (int i = 0; i < KQWL_NBUCKETS; i++) TAILQ_INIT(&wl.kqwl_queue[i]);
	TAILQ_INIT(&wl.kqwl_suppressed); wl.kqwl_state = KQ_WORKLOOP; wl.kqwl_dynamicid = (uint64_t)&outer;
	outer = idle; inner = OWNED(T);
}
static int hint(uint64_t value) { return event(T->port, ADD, 0x388, &inner, 0x30fffffffe, value, 0); }                 /* by W, about T */
static void waits(thread_t t, int32_t pp) { current = t; check(!event(t->port, ADD, NOTE_WL_SYNC_WAIT, NULL, 0, outer, pp), "a wait is accepted"); }
static int request(int32_t pp) { return event((uint64_t)&outer, REQUEST, 0x111, &outer, 0x3700000001, outer, pp); }      /* enqueued, without an owner */
static int found(void) { return event((uint32_t)outer | 3, ADD, 0x188, &outer, 0x3800000002, outer, 0); }                          /* the outer queue's owner */
static void hand(thread_t t) { outer = OWNED(t); check(!event(t->port, ADD, 0x88, &outer, 0, outer, 0), "a hand-over is accepted"); }
static void ends(thread_t t) { check(!event(t->port, END, 0x28, NULL, 0, outer, 0), "the end of a wait is accepted"); }
static void clean(const char *what) {
	bool ok = !wl.kqwl_owner && !wl.kqwl_request.tr_state && !(wl.kqwl_state & 0x4000);
	for (int i = 0; i < 8; i++) ok = ok && !threads[i].refs && !threads[i].overrides && !threads[i].asleep;
	for (int i = 0; i < 16; i++) ok = ok && !knotes[i].used;
	check(ok, what);
}
/* The outer queue is T's: T runs, then hands both queues to W. */
static void rest(const char *what) {
	check(!T->asleep && W->asleep, what);
	current = T; inner = OWNED(W); hand(W); if (find(T->port)) ends(T);
	check(!W->asleep, "W runs after T");
	current = W; outer = idle; ends(W); clean("nothing is left behind");
}

static void t_waits(void) {
	fresh(); outer = OWNED(A);
	current = T; check(!found() && wl.kqwl_owner == A, "the owner of the outer queue is known"); waits(T, DEFAULT);
	current = W; check(!hint(inner), "a hint about a thread that waits is accepted"); waits(W, DEFAULT);
	check(T->asleep && wl.kqwl_owner == A, "a hint wakes nobody and changes no owner");
	current = A; hand(T); ends(A); rest("T runs when it gets the outer queue");
}
static void t_comes(void) {
	fresh(); outer = OWNED(A);
	current = W; check(!hint(inner), "a hint about a thread under way is accepted"); waits(W, DEFAULT);
	check(!find(T->port), "a hint leaves nothing in the kernel");
	current = T; check(!found() && wl.kqwl_owner == A, "the owner of the outer queue replaces T"); waits(T, DEFAULT);
	check(T->asleep, "T waits for the outer queue although there was a hint about it");
	current = A; hand(T); ends(A); rest("T runs when it gets the outer queue");
}
static void t_past(void) {
	fresh(); const uint64_t seen = inner; inner = OWNED(A);
	current = W; check(!hint(seen) && !wl.kqwl_owner && !find(T->port), "a hint that is out of date does nothing");
	clean("not even that");
}
static void block(int32_t first, int32_t second, bool early) {
	fresh();
	current = W; if (early) { check(!hint(inner), "hint"); waits(W, second); }
	current = A; outer = enqueued; check(!request(first) && kqr_thread_requested_pending(&wl.kqwl_request), "a block sent to the outer queue asks for a worker");
	current = W; if (!early) { check(!hint(inner), "hint"); waits(W, second); }
	current = T; check(!request(second), "T asks for a worker too"); waits(T, second);
	const int n = worker(S);
	check(n > 0, "a block sent to the outer queue: the worker gets it, whatever hint there was");
	if (n <= 0) { check(worker(S) > 0, " and no other worker comes for it"); return; }
	hand(T); check(!event((uint64_t)&outer, 7, 0x101, &outer, 1, outer, 0), "the worker takes its request back");
	kqlock(&wl); check(kqworkloop_end_processing(&wl, KQ_PROCESSING, KEVENT_FLAG_PARKING) == 0, "and parks"); kqunlock(&wl);
	rest("T runs after the block");
}
int main(void) {
	t_waits(); t_comes(); t_past();
	block(DEFAULT, INITIATED, false); block(DEFAULT, DEFAULT, true); block(DEFAULT, DEFAULT, false);
	if (!bad) puts("PASS dispatch_sync on nested queues: a hint wakes nobody, leaves nothing and holds up no worker");
	return bad;
}
