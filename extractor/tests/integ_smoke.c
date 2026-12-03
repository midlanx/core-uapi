/* Smoke del binario: midland-uapi-extract sin argumentos sale con 2 y el uso en stderr. Es la única prueba
 * que corre el extractor como proceso; argv[1] es su ruta (la pasa Meson). */
#include <spawn.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

#include "tap.h"

extern char **environ;

int main(int argc, char **argv)
{
	if (argc != 2) {
		(void)fprintf(stderr, "uso: integ_smoke RUTA-DEL-EXTRACTOR\n");
		return 2;
	}
	int fds[2];
	if (pipe(fds) != 0)
		return 1;
	posix_spawn_file_actions_t fa;
	posix_spawn_file_actions_init(&fa);
	posix_spawn_file_actions_adddup2(&fa, fds[1], 2);
	posix_spawn_file_actions_addclose(&fa, fds[0]);
	pid_t pid;
	char *args[] = { argv[1], nullptr };
	int e = posix_spawn(&pid, argv[1], &fa, nullptr, args, environ);
	posix_spawn_file_actions_destroy(&fa);
	close(fds[1]);
	if (!ok(e == 0, "el extractor arranca"))
		return tap_done();
	char out[4096] = "";
	size_t n = 0;
	ssize_t r;
	while (n < sizeof out - 1 && (r = read(fds[0], out + n, sizeof out - 1 - n)) > 0)
		n += (size_t)r;
	close(fds[0]);
	int st;
	waitpid(pid, &st, 0);
	ok(WIFEXITED(st) && WEXITSTATUS(st) == 2, "sin argumentos sale con 2");
	ok(strncmp(out, "uso: midland-uapi-extract --kernel DIR", 38) == 0, "y escribe el uso en stderr");
	return tap_done();
}
