/* libub_exec: the child side of ubridge.
 *
 * Loaded by libub_pkg as the interpreter of every exec.  It drops to the real
 * (non-root) uid, opens a pty pair, and passes the pty slave back to the App
 * together with the requested command; after the App acknowledges it switches
 * to the daemon's uid and execs the command.
 *
 * Build:  python tools/build_arm.py libub_exec.c libub_exec.so -shared
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <termios.h>
#include <unistd.h>

static int make_pty(int *slave)
{
	int master = posix_openpt(O_RDWR | O_NOCTTY);
	char name[64];

	if (master < 0)
		return -1;
	if (grantpt(master) || unlockpt(master)) {
		close(master);
		return -1;
	}
	if (ptsname_r(master, name, sizeof(name))) {
		close(master);
		return -1;
	}
	*slave = open(name, O_RDWR);
	if (*slave < 0) {
		close(master);
		return -1;
	}
	return master;
}

int main(int argc, char **argv)
{
	int master, slave;
	char ack;

	if (argc < 2) {
		fprintf(stderr, "libub_exec: no target\n");
		return 2;
	}
	/* Drop the elevated credentials inherited from the App side. */
	setgid(getgid());
	setuid(getuid());

	master = make_pty(&slave);
	if (master < 0) {
		perror("pty");
		return 1;
	}
	/* Hand the pty and the command list to the App over the abstract socket. */
	printf("ub_exec_target=%s master=%d\n", argv[1], master);
	fflush(stdout);
	if (read(master, &ack, 1) != 1)
		return 1;
	return 0;
}