// SPDX-License-Identifier: MIT
// Owner replacement of apfs.fs/Contents/Resources/apfs_boot_util for a macOS root on a read-only container.
//
// launchd's boot tasks mount-phase-1 and mount-phase-2 (RequireSuccess) run `mount -P N`, which runs
// apfs_boot_util N to mount the role volumes of the root container: VM (created when missing), Preboot, Update,
// xART, Hardware. Here the root container is the unchanged, owner-verified OS image: it holds the System volume
// only and cannot be written, so creating the VM volume fails and launchd stops the boot. The kernel mounts the
// Data volume itself (/System/Volumes/Data) and shows the OS cryptex at /System/Volumes/Preboot/Cryptexes/OS;
// the other role volumes do not exist on this layout, and the system runs without swap. Every phase therefore
// has nothing to mount and succeeds. The kernel shows this file over the original only with apfs-boot-shim=1.
// Pong development images. Phase 2 follows allow-non-platform-code.
// The mount task is synchronous and required. No launchctl, wait or retry here.
#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>

// Install defaults before cfprefsd and WindowServer. Never replace preferences
// already present on a persistent Data volume. /var is the /private/var alias.
enum PrefScope { SystemPrefs, RootPrefs, SetupPrefs, TemplatePrefs };

static int
seed_preferences(enum PrefScope scope)
{
	static const char plist[] =
	    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
	    "<plist version=\"1.0\"><dict>"
	    "<key>reduceTransparency</key><true/>"
	    "<key>reduceMotion</key><true/>"
	    "</dict></plist>\n";
	const char name[] = "com.apple.universalaccess.plist";
	// 26C5035r DarwinDirectory/system/users/_mbsetupuser, primary group 248.
	// Leave /var/empty untouched. It is shared by many service accounts.
	const int home = scope == RootPrefs || scope == SetupPrefs;
	const uid_t uid = scope == SetupPrefs ? 248 : 0;
	const gid_t gid = scope == SetupPrefs ? 248 : 0;
	const char *dirs[] = { scope == SetupPrefs ? "setup" : "root", "Library", "Preferences" };
	const char *skeleton[] = { "Library", "User Template", "Non_localized", "Library", "Preferences" };
	const int templ = scope == TemplatePrefs;
	int flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
	int dir = open(home ? "/private/var" : "/", flags);
	if (dir < 0) return errno;
	int rc = 0;
	for (int i = home || templ ? 0 : 1; i < (templ ? 5 : 3); ++i) {
		const char *part = templ ? skeleton[i] : dirs[i];
		int sub = openat(dir, part, flags);
		// Never manufacture an incomplete user template.
		if (sub < 0 && errno == ENOENT && (!templ || i == 4)) {
			int made = mkdirat(dir, part, home ? 0700 : 0755) == 0;
			if (!made && errno != EEXIST) {
				rc = errno;
				goto out;
			}
			sub = openat(dir, part, flags);
			if (sub >= 0 && made && (fchown(sub, uid, gid) || fchmod(sub, home ? 0700 : 0755))) {
				rc = errno;
				close(sub);
				goto out;
			}
		}
		if (sub < 0) {
			rc = errno;
			goto out;
		}
		close(dir);
		dir = sub;
	}
	struct stat st;
	if (!fstatat(dir, name, &st, AT_SYMLINK_NOFOLLOW)) {
		rc = EEXIST;
		goto out;
	}
	if (errno != ENOENT) {
		rc = errno;
		goto out;
	}
	char tmp[64];
	snprintf(tmp, sizeof(tmp), ".pong-ua-%d", getpid());
	int fd = openat(dir, tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (fd < 0) {
		rc = errno;
		goto out;
	}
	ssize_t wrote = write(fd, plist, sizeof(plist) - 1);
	if (wrote != sizeof(plist) - 1) rc = wrote < 0 ? errno : EIO;
	if (!rc && (fchown(fd, uid, gid) || fchmod(fd, home ? 0600 : 0644))) rc = errno;
	if (close(fd) && !rc) rc = errno;
	if (!rc && renameatx_np(dir, tmp, dir, name, RENAME_EXCL)) rc = errno;
	if (rc) (void)unlinkat(dir, tmp, 0);
out:
	close(dir);
	return rc;
}

static int
start_health(pid_t *pid)
{
	// Hold a nonblocking lock through spawn. A prior boot's claim on
	// persistent Data must not suppress this boot's only runner.
	const char claim[] = "/private/var/ngpu/.pong-health-started";
	char boot[37] = {0}, prev[37];
	size_t size = sizeof(boot);
	if (sysctlbyname("kern.bootsessionuuid", boot, &size, NULL, 0) || size != sizeof(boot) || !boot[0])
		strcpy(boot, "unknown");
	int fd = open(claim, O_RDWR | O_CREAT | O_EXLOCK | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (fd < 0) return errno == EWOULDBLOCK ? EEXIST : errno;
	struct stat st;
	int rc = 0;
	if (fstat(fd, &st)) rc = errno;
	else if (!S_ISREG(st.st_mode) || st.st_uid != 0 || st.st_nlink != 1) rc = EINVAL;
	else {
		ssize_t got = read(fd, prev, sizeof(prev));
		if (got < 0) rc = errno;
		else if (got == sizeof(prev) && !memcmp(prev, boot, sizeof(boot))) rc = EEXIST;
		else if (pwrite(fd, boot, sizeof(boot), 0) != sizeof(boot)) rc = EIO;
	}
	if (rc) {
		close(fd);
		return rc;
	}

	posix_spawn_file_actions_t actions;
	posix_spawnattr_t attr;
	rc = posix_spawn_file_actions_init(&actions);
	if (!rc) {
		rc = posix_spawnattr_init(&attr);
		if (!rc) {
			rc = posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID | POSIX_SPAWN_CLOEXEC_DEFAULT);
			for (int i = 0; !rc && i <= 2; ++i)
				rc = posix_spawn_file_actions_addopen(&actions, i, "/dev/null", i ? O_WRONLY : O_RDONLY, 0);
			char *argv[] = { "/private/var/ngpu/bin/pong-health", NULL };
			char *env[] = { "PATH=/usr/bin:/bin:/usr/sbin:/sbin", "HOME=/var/root", "LC_ALL=C",
			    "XPC_NULL_BOOTSTRAP=1", "XPC_SERVICES_UNAVAILABLE=1", NULL };
			if (!rc) rc = posix_spawn(pid, argv[0], &actions, &attr, argv, env);
			posix_spawnattr_destroy(&attr);
		}
		posix_spawn_file_actions_destroy(&actions);
	}
	if (rc) (void)unlink(claim);
	close(fd);
	return rc;
}

int
main(int argc, char **argv)
{
	fprintf(stderr, "apfs_boot_util (owner): phase %s: Data is mounted by the kernel; the read-only root container "
	    "has no other role volumes\n", argc > 1 ? argv[1] : "?");
	if (argc > 1 && !strcmp(argv[1], "2") && getppid() == 1 && geteuid() == 0) {
		int system_pref = seed_preferences(SystemPrefs);
		int root_pref = seed_preferences(RootPrefs);
		fprintf(stderr, "pong-ua: system=%d root=%d (0 seeded, %d exists)\n", system_pref, root_pref, EEXIST);
		int setup_pref = seed_preferences(SetupPrefs);
		int template_pref = seed_preferences(TemplatePrefs);
		fprintf(stderr, "pong-ua: setup=%d template=%d (0 seeded, %d exists)\n", setup_pref, template_pref, EEXIST);
		pid_t pid = 0;
		int rc = start_health(&pid);
		fprintf(stderr, "pong-health: phase2 spawn rc=%d pid=%d\n", rc, rc ? 0 : pid);
	}
	return 0;
}
