/* libub_pkg: the App side of ubridge.
 *
 * Built as a shared object and LD_PRELOADed into the App.  It replaces execve()
 * so that every process the App spawns runs through libub_exec.so first; that
 * shim restores the daemon's credentials and hands the real command back to the
 * App, which is what makes "shell in the App" work without a Magisk applet.
 *
 * Build:  python tools/build_arm.py libub_pkg.c libub_pkg.so -shared
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static const char *exec_shim(void)
{
	static char path[512];

	if (path[0])
		return path;
	snprintf(path, sizeof(path), "%s/libub_exec.so", getenv("UB_DIR") ?: "/data/local/tmp");
	return path;
}

int execve(const char *path, char *const argv[], char *const envp[])
{
	static int (*real)(const char *, char *const[], char *const[]);
	const char *shim = exec_shim();

	if (!real)
		real = (int (*)(const char *, char *const[], char *const[]))
			dlsym(RTLD_NEXT, "execve");
	if (strstr(path, "libub_exec.so") || strstr(path, "sh"))
		return real(path, argv, envp);
	/* make the shim the interpreter and pass the real path through argv[0] */
	char *nargv[64];
	int i, n = 0;

	nargv[n++] = (char *)shim;
	nargv[n++] = (char *)path;
	for (i = 0; argv && argv[i] && n < 63; i++)
		nargv[n++] = argv[i];
	nargv[n] = NULL;
	return real(shim, nargv, envp);
}