/* probe_sock: is a unix socket in the *target's* namespace reachable from here?
 *
 * Build:  python tools/build_arm.py probe_sock.c probe_sock.exe
 * Usage:  adb push probe_sock.exe /data/local/tmp/
 *         adb shell /data/local/tmp/probe_sock.exe /dev/.hwroot_dev/sock
 *
 * enter_ns() setns()es into the target's mount namespace before connecting, so a
 * negative result from a normal shell says nothing about magiskd's namespace.
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>

static int enter_ns(pid_t pid)
{
	char path[64];
	int fd;

	snprintf(path, sizeof(path), "/proc/%d/ns/mnt", pid);
	fd = open(path, O_RDONLY);
	if (fd < 0)
		return -1;
	setns(fd, CLONE_NEWNS);
	close(fd);
	return 0;
}

int main(int argc, char **argv)
{
	struct sockaddr_un sa = { .sun_family = AF_UNIX };
	int fd;

	if (argc < 3) {
		printf("usage: probe_sock <path> <pid>\n");
		return 2;
	}
	enter_ns((pid_t)atoi(argv[2]));
	strncpy(sa.sun_path, argv[1], sizeof(sa.sun_path) - 1);
	fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0 || connect(fd, (struct sockaddr *)&sa, sizeof(sa))) {
		printf("[-] %s: not reachable\n", argv[1]);
		return 1;
	}
	printf("[+] %s: reachable\n", argv[1]);
	return 0;
}