#include "syscall.h"

#include <stdarg.h>
#include <string.h>

#include "an_model.h"
#include "util.h"

[[gnu::format(printf, 3, 4)]] static void say(char *err, size_t n, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	(void)vsnprintf(err, n, fmt, ap);
	va_end(ap);
}

tbl_line_t tbl_line(const char *line, unsigned *nr, char *name, size_t namen, bool *noreturn, char *err, size_t n)
{
	*noreturn = strncmp(line, "__SYSCALL_NORETURN(", 19) == 0;
	const char *p = *noreturn ? line + 19 : (strncmp(line, "__SYSCALL(", 10) == 0 ? line + 10 : nullptr);
	if (!p)
		return TBL_SKIP;
	char entry[256];
	if (sscanf(p, "%u, %255[a-z0-9_]", nr, entry) != 2) {
		say(err, n, "línea de tabla inesperada: %s", line);
		return TBL_ERR;
	}
	if (strncmp(entry, "sys_", 4) != 0 || strcmp(entry, "sys_ni_syscall") == 0)
		return TBL_SKIP;
	(void)snprintf(name, namen, "%s", entry + 4);
	return TBL_ENTRY;
}

bool tbl_read(FILE *f, const char *path, syscall_t *sys, size_t max, size_t *nsys, char *err, size_t n)
{
	char line[512];
	while (fgets(line, sizeof line, f)) {
		unsigned nr;
		char name[256];
		bool noreturn;
		switch (tbl_line(line, &nr, name, sizeof name, &noreturn, err, n)) {
		case TBL_SKIP:
			continue;
		case TBL_ERR:
			return false;
		case TBL_ENTRY:
			break;
		}
		if (*nsys == max) {
			say(err, n, "demasiadas syscalls");
			return false;
		}
		sys[(*nsys)++] = (syscall_t){ .name = xstrdup(name), .nr = nr, .noreturn = noreturn, .wanted = true };
	}
	if (*nsys == 0) {
		say(err, n, "la tabla %s no tiene ninguna syscall (¿cambió el formato?)", path);
		return false;
	}
	return true;
}

bool skip_arg(const char *a, bool *skip_next)
{
	if (strcmp(a, "-c") == 0)
		return true;
	if (strcmp(a, "-o") == 0) {
		*skip_next = true;
		return true;
	}
	/* -Wp,-MMD escribe archivos de dependencias: no corresponde al leer. */
	return strncmp(a, "-Wp,-MMD", 8) == 0 || strncmp(a, "-Wp,-MD", 7) == 0;
}

const char *direction(unsigned f, const tdesc_t *t)
{
	if ((f & PF_IN) && (f & PF_OUT))
		return "inout";
	if (f & PF_OUT)
		return "out";
	if (f & PF_IN)
		return "in";
	if (t->kind == T_PTR && t->is_const)
		return "in"; /* evidencia: const */
	return t->kind == T_PTR ? "unknown" : "value";
}

void emit_flags(json_t *j, unsigned f)
{
	static const struct {
		unsigned bit;
		const char *name;
	} NAMES[] = {
		{ PF_IN, "in" },
		{ PF_OUT, "out" },
		{ PF_STRING, "string" },
		{ PF_FD_BORROW, "fd_borrow" },
		{ PF_FD_CONSUME, "fd_consume" },
		{ PF_HIDDEN_PTR, "hidden_ptr" },
	};
	json_arr_begin(j, "flags");
	for (size_t i = 0; i < sizeof NAMES / sizeof NAMES[0]; i++)
		if (f & NAMES[i].bit)
			json_str(j, nullptr, NAMES[i].name);
	json_arr_end(j);
}

int by_nr(const void *a, const void *b)
{
	const syscall_t *x = a, *y = b;
	return (x->nr > y->nr) - (x->nr < y->nr);
}
