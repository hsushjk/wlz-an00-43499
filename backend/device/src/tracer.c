/* tracer: ptrace a payload process and dump the syscalls around a crash.
 *
 * Build:  python tools/build_arm.py tracer.c tracer.exe
 * Usage:  adb push tracer.exe /data/local/tmp/
 *         adb shell /data/local/tmp/tracer.exe /data/local/tmp/libexp.so --no-reboot
 *
 * The payload is started under PTRACE_TRACEME with -c so its first signal is
 * caught; every later syscall is logged with its number and two arguments until
 * the process dies.  That is usually enough to see which kernel interface the
 * payload was touching when it panicked the device.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ptrace.h>
#include <sys/types.h>
#include <sys/user.h>
#include <sys/wait.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	struct user_regs_struct regs;
	pid_t pid;
	int status, n = 0;

	if (argc < 2) {
		printf("usage: tracer <payload.so> [payload args...]\n");
		return 2;
	}
	pid = fork();
	if (pid == 0) {
		ptrace(PTRACE_TRACEME, 0, 0, 0);
		execv("/bin/sh", (char * const[]){ "sh", "-c",
			"exec \"$@\"", "sh", argv[1], argv[2], argv[3], NULL });
		_exit(127);
	}
	waitpid(pid, &status, 0);
	ptrace(PTRACE_SETOPTIONS, pid, 0, PTRACE_O_TRACESYSGOOD);
	for (;;) {
		if (ptrace(PTRACE_SYSCALL, pid, 0, 0))
			break;
		if (waitpid(pid, &status, 0) < 0)
			break;
		if (WIFEXITED(status)) {
			printf("[*] payload exited: %d\n", WEXITSTATUS(status));
			break;
		}
		if (WIFSIGNALED(status)) {
			printf("[!] payload killed by signal %d\n", WTERMSIG(status));
			break;
		}
		ptrace(PTRACE_GETREGS, pid, 0, &regs);
		printf("[%d] nr=%llu arg0=0x%llx arg1=0x%llx\n", n++,
		       regs.regs[8], regs.regs[0], regs.regs[1]);
	}
	return 0;
}