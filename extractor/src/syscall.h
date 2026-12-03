/* syscall.h — las syscalls del IR: la tabla del kernel, la dirección de cada parámetro y su JSON.
 *
 * No conoce libclang: el adaptador (sysfind.c) llena los parámetros desde el TU.
 */
#pragma once
#include <stddef.h>
#include <stdio.h>

#include "json.h"
#include "tdesc.h"

#define SYS_MAX_PARAMS 6
#define SYS_MAX 1024

typedef struct {
	char *name;
	unsigned nr;
	bool noreturn;
	bool wanted; /* con manifiesto: la pide algún patrón `syscall` */
	bool found;
	char *src;
	unsigned line;
	int nparams;
	char *pname[SYS_MAX_PARAMS];
	tdesc_t *ptype[SYS_MAX_PARAMS];
	unsigned pflags[SYS_MAX_PARAMS];
	char *pevidence[SYS_MAX_PARAMS];
	bool creates_fd;
	char *creates_evidence;
	bool ret_fd, ret_other;
} syscall_t;

typedef enum {
	TBL_SKIP,  /* no es una entrada, o es una que no se extrae (sys_ni_syscall, compat) */
	TBL_ENTRY, /* *nr, name y *noreturn valen */
	TBL_ERR,   /* el formato no es el esperado: mensaje en err */
} tbl_line_t;

/* Una línea de la salida de scripts/syscalltbl.sh: `__SYSCALL(nr, sys_x)` o `__SYSCALL_NORETURN(nr, sys_x)`.
 * name recibe el nombre sin `sys_` (namen bytes). */
tbl_line_t tbl_line(const char *line, unsigned *nr, char *name, size_t namen, bool *noreturn, char *err, size_t n);
/* La tabla entera: cada entrada pasa a sys[*nsys] (hasta max). false si una línea tiene otro formato, si
 * no entran o si la tabla no tiene ninguna syscall. */
bool tbl_read(FILE *f, const char *path, syscall_t *sys, size_t max, size_t *nsys, char *err, size_t n);

/* ¿Se saca este argumento de la línea de compilación de kbuild al leer con libclang? (`-c`, `-o X`, y los
 * que escriben archivos de dependencias). *skip_next: también el siguiente. */
bool skip_arg(const char *a, bool *skip_next);
/* "in", "out", "inout", "value" o "unknown", por los flags del análisis y el tipo del parámetro. */
const char *direction(unsigned flags, const tdesc_t *t);
/* El array "flags" de un parámetro. */
void emit_flags(json_t *j, unsigned flags);
/* Orden por número de syscall (qsort). */
int by_nr(const void *a, const void *b);
