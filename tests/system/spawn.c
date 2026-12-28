/*
 * struct _posix_spawnattr (bsd/sys/spawn_internal.h) is filled by macOS 27's libsystem_kernel and read by our macOS 26 kernel, which cannot tell
 * another layout. This Mac's own library fills one here, and our structure has to find each value where it was put. Needs macOS 27 on the Mac.
 */
#include <mach/machine.h>
#include <mach/task_policy.h>
#include <signal.h>
#include <spawn.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/resource.h>
#include <sys/spawn.h>
#include <malloc/malloc.h>

#define NBINPREFS 4
typedef void *_posix_spawn_port_actions_t, *_posix_spawn_mac_policy_extensions_t;
#include "spawnattr.inc"

extern int posix_spawnattr_set_crash_count_np(posix_spawnattr_t *, uint32_t count, uint32_t throttle_seconds);
extern int posix_spawnattr_set_kqworklooplimit_ext(posix_spawnattr_t *, uint32_t soft, uint32_t hard);
extern int posix_spawnattr_set_conclavememlimit_ext(posix_spawnattr_t *, uint32_t megabytes);
extern int posix_spawnattr_set_use_sanitizers_np(posix_spawnattr_t *, uint8_t) __attribute__((weak_import));
extern int posix_spawnattr_set_launch_type_np(posix_spawnattr_t *, uint8_t);
extern int posix_spawnattr_set_crash_behavior_deadline_np(posix_spawnattr_t *, uint64_t, uint32_t);
extern int posix_spawnattr_set_portlimits_ext(posix_spawnattr_t *, uint32_t soft, uint32_t hard);
extern int posix_spawnattr_set_filedesclimit_ext(posix_spawnattr_t *, uint32_t soft, uint32_t hard);
extern int posix_spawnattr_set_threadlimit_ext(posix_spawnattr_t *, int);

static int wrong;
#define SAME(field, value) do { if ((uint64_t)a->field != (uint64_t)(value)) { printf(#field " is %llu, not %llu\n", (uint64_t)a->field, (uint64_t)(value)); wrong++; } } while (0)

int main(void)
{
	posix_spawnattr_t attributes;
	if (posix_spawnattr_init(&attributes) || !posix_spawnattr_set_use_sanitizers_np) { printf("this is no macOS 27\n"); return 77; }
	const struct _posix_spawnattr *a = attributes;
	posix_spawnattr_setflags(&attributes, 0x1234); posix_spawnattr_setpgroup(&attributes, 101);
	posix_spawnattr_set_threadlimit_ext(&attributes, 102); posix_spawnattr_set_portlimits_ext(&attributes, 103, 104);
	posix_spawnattr_set_filedesclimit_ext(&attributes, 105, 106); posix_spawnattr_set_crash_behavior_deadline_np(&attributes, 107, 0);
	posix_spawnattr_set_launch_type_np(&attributes, 3); posix_spawnattr_set_use_sanitizers_np(&attributes, 1);
	posix_spawnattr_set_crash_count_np(&attributes, 108, 109); posix_spawnattr_set_kqworklooplimit_ext(&attributes, 110, 111);
	posix_spawnattr_set_conclavememlimit_ext(&attributes, 112);
	SAME(psa_flags, 0x1234); SAME(psa_pgroup, 101); SAME(psa_thread_limit, 102); SAME(psa_port_soft_limit, 103); SAME(psa_port_hard_limit, 104);
	SAME(psa_filedesc_soft_limit, 105); SAME(psa_filedesc_hard_limit, 106); SAME(psa_crash_behavior_deadline, 107); SAME(psa_launch_type, 3);
	SAME(psa_use_sanitizers, 1); SAME(psa_crash_count, 108); SAME(psa_throttle_timeout, 109); SAME(psa_kqworkloop_soft_limit, 110);
	SAME(psa_kqworkloop_hard_limit, 111); SAME(psa_conclave_mem_limit, 112); SAME(psa_sec_flags, 0);
	SAME(psa_ports, 0); SAME(psa_mac_extensions, 0); SAME(psa_persona_info, 0); SAME(psa_conclave_id, 0);
	if (malloc_size(a) < sizeof *a) { printf("the library's structure is shorter: %zu\n", malloc_size(a)); wrong++; }
	if (!wrong) printf("20 fields where this Mac's library puts them, %zu bytes\n", sizeof *a);
	return wrong != 0;
}
