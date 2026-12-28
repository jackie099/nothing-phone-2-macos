/*
 * Inert board symbols for the stage-1 pong kernel (no display, GPU, storage or sleep drivers yet).
 *
 * The macOS patch series and ArmCpu refer to symbols that the reference port's board drivers and
 * board patches define. Without those drivers the kernel link fails on them, so this file defines each
 * with the value that means "feature absent". The definitions are strong on purpose: weak definitions leave
 * chained-fixup weak binds in the kernel, which XnuPrelink refuses ("Chained fixup imports are not supported").
 * When a real provider arrives (a driver, or an XNU file a later CONFIG_XNU_* option compiles in), the link reports
 * a duplicate symbol: delete that stub here.
 *
 * No headers: plain C types with the same size and representation as the kernel's (cpu_id_t is a
 * pointer, boolean_t an int, dev_t an int32_t, NODEV is (dev_t)-1).
 */

#define PONG_STUB __attribute__((used, visibility("default")))

/*
 * PSCI idle and platform sleep hooks. XNU calls them only from the reference port's board patches
 * (sheng-psci-idle.patch, sheng-platform-sleep.patch), which this board does not carry; ArmCpu stores
 * into them only with the boot arguments armcpu-psci-idle=N or platform-sleep=1 (ArmCpu.cpp start()), which this
 * board must not pass while no XNU code calls the hooks. They stay NULL. Types as in sheng-psci-idle.patch.
 */
PONG_STUB int (*arm64_platform_idle_enter_hook)(void *cpu_id, int no_local_timer, int (*migrate_local_timers)(void)) = 0;
PONG_STUB void (*arm64_platform_idle_resume_hook)(void *cpu_id) = 0;
PONG_STUB void (*arm64_platform_sleep_hook)(int boot_cpu) = 0;

/* Process-exit trace (kern_exit.c, macOS series). The reference port prints it from its boot UI probe. */
PONG_STUB void native_exit_trace(int pid, const char *name, int status)
{
	(void)pid;
	(void)name;
	(void)status;
}

/* Owner root audit results: defined in bsd_init.c (CONFIG_XNU_OWNER_ROOT_AUDIT=y in the root variant). */

/* GPU and sleep state that ArmCpu's idle policy reads (ArmCpu.cpp). No GPU work, awake. native_legacy_panel_off is
 * defined by NativeLegacyDisplay.cpp (build-pong-display.py, CONFIG_XNU_NATIVE_LEGACY_DISPLAY=y). */
PONG_STUB volatile unsigned int sheng_system_sleeping = 0;
PONG_STUB volatile unsigned int native_external_display_active = 0; /* the USB port gives no picture */
PONG_STUB _Bool sheng_sched_has_active_gpu_render(void)
{
	return 0;
}
