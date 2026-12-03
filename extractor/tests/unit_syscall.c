/* La tabla de syscalls por línea, skip_arg, direction, emit_flags y by_nr (syscall.h). */
#include <stdlib.h>

#include "an_model.h"
#include "syscall.h"
#include "tap.h"

static void entry(const char *line, unsigned nr, const char *name, bool noreturn)
{
	unsigned n = 0;
	char got[256] = "", err[512] = "";
	bool nret = !noreturn;
	tbl_line_t r = tbl_line(line, &n, got, sizeof got, &nret, err, sizeof err);
	if (!ok(r == TBL_ENTRY && n == nr && strcmp(got, name) == 0 && nret == noreturn, "`%.*s` es la syscall %u %s%s",
	        (int)strcspn(line, "\n"), line, nr, name, noreturn ? " (noreturn)" : ""))
		diag("  r=%d nr=%u name=%s noreturn=%d err=%s", r, n, got, nret, err);
}

static void skip(const char *line, const char *why)
{
	unsigned n;
	char got[256], err[512];
	bool nret;
	ok(tbl_line(line, &n, got, sizeof got, &nret, err, sizeof err) == TBL_SKIP, "`%.*s` se saltea: %s",
	   (int)strcspn(line, "\n"), line, why);
}

static bool read_text(const char *text, syscall_t *sys, size_t max, size_t *nsys, char *err, size_t n)
{
	FILE *f = fmemopen((void *)text, strlen(text), "r");
	bool r = tbl_read(f, "tbl.h", sys, max, nsys, err, n);
	(void)fclose(f);
	return r;
}

static void sys_free(syscall_t *sys, size_t n)
{
	for (size_t i = 0; i < n; i++)
		free(sys[i].name);
}

static void tabla(void)
{
	diag("la salida de scripts/syscalltbl.sh");
	entry("__SYSCALL(0, sys_read)\n", 0, "read", false);
	entry("__SYSCALL(257, sys_openat)", 257, "openat", false);
	entry("__SYSCALL_NORETURN(60, sys_exit)\n", 60, "exit", true);
	entry("__SYSCALL(435, sys_clone3)\n", 435, "clone3", false);
	skip("__SYSCALL(335, sys_ni_syscall)\n", "no implementada");
	skip("__SYSCALL(13, compat_sys_rt_sigaction)\n", "no empieza con sys_");
	skip("/* comentario */\n", "no es una entrada");
	skip("\n", "línea vacía");
	skip("#define X 1\n", "otra cosa");
	unsigned n;
	char got[256], err[512];
	bool nret;
	ok(tbl_line("__SYSCALL(x, sys_read)\n", &n, got, sizeof got, &nret, err, sizeof err) == TBL_ERR &&
	           strcmp(err, "línea de tabla inesperada: __SYSCALL(x, sys_read)\n") == 0,
	   "una entrada con otro formato falla, con la línea");
	ok(tbl_line("__SYSCALL(1)\n", &n, got, sizeof got, &nret, err, sizeof err) == TBL_ERR,
	   "una entrada sin nombre falla");

	syscall_t sys[4];
	size_t nsys = 0;
	ok(read_text("/* generado */\n__SYSCALL(0, sys_read)\n__SYSCALL(335, sys_ni_syscall)\n"
	             "__SYSCALL_NORETURN(60, sys_exit)\n",
	             sys, 4, &nsys, err, sizeof err) &&
	           nsys == 2 && sys[1].nr == 60 && sys[1].noreturn && sys[0].wanted && sys[1].wanted,
	   "la tabla entera: dos syscalls, pedidas por omisión");
	sys_free(sys, nsys);
	nsys = 0;
	ok(!read_text("/* nada */\n", sys, 4, &nsys, err, sizeof err) &&
	           strcmp(err, "la tabla tbl.h no tiene ninguna syscall (¿cambió el formato?)") == 0,
	   "una tabla vacía falla");
	ok(!read_text("__SYSCALL(0, sys_read)\n__SYSCALL(1, sys_write)\n", sys, 1, &nsys, err, sizeof err) &&
	           strcmp(err, "demasiadas syscalls") == 0,
	   "más syscalls que lugar falla");
	sys_free(sys, nsys);
	nsys = 0;
	ok(!read_text("__SYSCALL(0, sys_read)\n__SYSCALL(z, sys_write)\n", sys, 4, &nsys, err, sizeof err) &&
	           strcmp(err, "línea de tabla inesperada: __SYSCALL(z, sys_write)\n") == 0,
	   "una línea mala en medio corta la lectura");
	sys_free(sys, nsys);
}

static void args(void)
{
	diag("la línea de compilación de kbuild, al leer con libclang");
	bool next = false;
	ok(skip_arg("-c", &next) && !next, "-c se saca");
	ok(skip_arg("-o", &next) && next, "-o se saca, con el siguiente");
	next = false;
	ok(skip_arg("-Wp,-MMD,fs/.open.o.d", &next) && !next, "-Wp,-MMD escribe dependencias: se saca");
	ok(skip_arg("-Wp,-MD,x.d", &next), "-Wp,-MD también");
	ok(!skip_arg("-DCONFIG_X=1", &next), "una definición queda");
	ok(!skip_arg("-O2", &next), "-O2 queda");
	ok(!skip_arg("-Wp,-D_FORTIFY_SOURCE", &next) && !next, "otro -Wp queda");
	ok(!skip_arg("fs/open.c", &next), "el archivo queda");
}

static void direcciones(void)
{
	diag("direction: los flags del análisis primero, después el tipo");
	tdesc_t i = { .kind = T_INT, .size = 4 };
	tdesc_t cp = { .kind = T_PTR, .size = 8, .is_const = true };
	tdesc_t p = { .kind = T_PTR, .size = 8 };
	is_str(direction(PF_IN | PF_OUT, &p), "inout", "IN y OUT: inout");
	is_str(direction(PF_OUT, &cp), "out", "OUT gana a const");
	is_str(direction(PF_IN | PF_STRING, &p), "in", "IN");
	is_str(direction(0, &cp), "in", "sin flags, un puntero a const es in");
	is_str(direction(PF_FD_BORROW, &p), "unknown", "un puntero sin evidencia es unknown");
	is_str(direction(PF_FD_BORROW, &i), "value", "un entero es value");
	is_str(direction(PF_HIDDEN_PTR, &i), "value", "un entero que se usa como puntero sigue siendo value");
}

static void flags(void)
{
	char *buf = nullptr;
	size_t len = 0;
	FILE *f = open_memstream(&buf, &len);
	json_t j;
	json_init(&j, f);
	json_obj_begin(&j, nullptr);
	emit_flags(&j, PF_IN | PF_OUT | PF_STRING | PF_FD_BORROW | PF_FD_CONSUME | PF_HIDDEN_PTR);
	emit_flags(&j, 0);
	json_obj_end(&j);
	(void)fclose(f);
	is_str(buf,
	       "{\n  \"flags\": [\n    \"in\",\n    \"out\",\n    \"string\",\n    \"fd_borrow\",\n    "
	       "\"fd_consume\",\n"
	       "    \"hidden_ptr\"\n  ],\n  \"flags\": []\n}\n",
	       "emit_flags: todos en orden fijo, y vacío");
	free(buf);
}

static void orden(void)
{
	syscall_t s[4] = { { .nr = 60 }, { .nr = 0 }, { .nr = 435 }, { .nr = 3 } };
	qsort(s, 4, sizeof *s, by_nr);
	ok(s[0].nr == 0 && s[1].nr == 3 && s[2].nr == 60 && s[3].nr == 435, "by_nr ordena por número");
	syscall_t a = { .nr = 7 }, b = { .nr = 7 };
	is_i64(by_nr(&a, &b), 0, "by_nr: el mismo número es igual");
}

int main(void)
{
	tabla();
	args();
	direcciones();
	flags();
	orden();
	return tap_done();
}
