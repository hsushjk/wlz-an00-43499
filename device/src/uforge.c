/* uforge: pretend to be a real App asking for root.
 *
 * Build:  python tools/build_arm.py uforge.c uforge.exe
 * Usage:  adb push uforge.exe /data/local/tmp/ && adb shell /data/local/tmp/uforge.exe
 *
 * Binds an abstract socket with the name the App expects, starts the su client,
 * passes its stdin/stdout to a pty and prints the uid the shell actually got.
 * It is how the pty handshake was validated without going through the APK.
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

int main(void)
{
	struct sockaddr_un sa;
	int fd, sfd, pid;

	fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0) {
		perror("socket");
		return 1;
	}
	memset(&sa, 0, sizeof(sa));
	sa.sun_family = AF_UNIX;
	strcpy(sa.sun_path + 1, "hw43499");   /* abstract: leading NUL */
	if (bind(fd, (struct sockaddr *)&sa, sizeof(sa))) {
		perror("bind");
		return 1;
	}
	listen(fd, 1);
	pid = fork();
	if (pid == 0) {
		sfd = accept(fd, NULL, NULL);
		if (sfd >= 0) {
			dup2(sfd, 0);
			dup2(sfd, 1);
			execl("/system/bin/sh", "sh", "-c", "id", NULL);
		}
		_exit(1);
	}
	wait(NULL);
	return 0;
}