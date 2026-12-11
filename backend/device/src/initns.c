/* initns: dump the mount namespace of a target pid from outside it.
 *
 * Build:  python tools/build_arm.py initns.c initns.exe
 * Usage:  adb shell /data/local/tmp/initns.exe 1588
 *
 * Prints the target's mount table (read through /proc/<pid>/mounts) side by side
 * with ours, so it is easy to see when magiskd lives in a private namespace and
 * a normal shell cannot see its /system/lib64 tmpfs, its sockets, or its files.
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static void dump(const char *tag, const char *path)
{
	char line[512];
	FILE *f = fopen(path, "re");

	printf("== %s ==\n", tag);
	if (!f) {
		printf("  (cannot open %s)\n", path);
		return;
	}
	while (fgets(line, sizeof(line), f))
		fputs(line, stdout);
	fclose(f);
}

int main(int argc, char **argv)
{
	char path[64];
	pid_t pid = 1;

	if (argc > 1)
		pid = (pid_t)atoi(argv[1]);
	snprintf(path, sizeof(path), "/proc/%d/mounts", pid);
	dump("target", path);
	dump("self", "/proc/self/mounts");

	snprintf(path, sizeof(path), "/proc/%d/ns/mnt", pid);
	int fd = open(path, O_RDONLY);
	if (fd >= 0 && setns(fd, CLONE_NEWNS) == 0) {
		dump("target ns (after setns)", "/proc/self/mounts");
		close(fd);
	}
	return 0;
}