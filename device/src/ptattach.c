/* ptattach: can the current SELinux domain attach to a target pid?
 *
 * Build:  python tools/build_arm.py ptattach.c ptattach.exe
 * Usage:  adb push ptattach.exe /data/local/tmp/ && adb shell /data/local/tmp/ptattach.exe 1
 *
 * Uses PTRACE_ATTACH (not seize) and prints the usual EPERM / ESRCH results.
 * The target needs to be stopped or already-debuggable; this helper only answers
 * "may I attach from this domain", which is enough to pick a payload entry point.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ptrace.h>
#include <sys/types.h>

int main(int argc, char **argv)
{
	pid_t pid = 1;

	if (argc > 1)
		pid = (pid_t)atoi(argv[1]);
	printf("[*] target pid      = %d\n", pid);
	if (ptrace(PTRACE_ATTACH, pid, 0, 0) < 0) {
		printf("[-] attach failed   : %d (%s)\n", errno, strerror(errno));
		return 1;
	}
	printf("[+] attach succeeded\n");
	waitpid(pid, NULL, 0);
	ptrace(PTRACE_DETACH, pid, 0, 0);
	return 0;
}