#include "defs.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

typedef struct {
	char *name;
	uint64_t bits;
	bool uns;
	int size;
	char *c;
	int hdr;
	unsigned line;
	const char *tu;
} const_t;

typedef struct {
	char *name;
	int hdr;
	unsigned line;
	char *c, *macro;
	char **params;
	size_t nparams;
	expr_t *dir, *type, *nr, *size;
	bool has_arg;
	char *arg_c, *arg_record;
	long long arg_size;
	const char *tu;
} ioctl_t;

typedef struct {
	char *name;
	int hdr;
	unsigned line;
	char *why;
} skip_t;

struct defs {
	const char *const *headers;
	const_t *consts;
	size_t nconsts, capconsts;
	ioctl_t *ioctls;
	size_t nioctls, capioctls;
	skip_t *skips;
	size_t nskips, capskips;
};

/* La macro que se está procesando: de dónde viene. */
typedef struct {
	defs_t *d;
	const cmacro_t *m;
	int hdr;
	unsigned line;
	const char *tu;
} site_t;

defs_t *defs_new(const char *const *headers)
{
	defs_t *d = calloc(1, sizeof *d);
	if (!d)
		die("%s", "sin memoria");
	d->headers = headers;
	return d;
}

static void ioctl_free(ioctl_t *io)
{
	for (size_t k = 0; k < io->nparams; k++)
		free(io->params[k]);
	free(io->params);
	free(io->name);
	free(io->macro);
	free(io->c);
	free(io->arg_c);
	free(io->arg_record);
	expr_free(io->dir);
	expr_free(io->type);
	expr_free(io->nr);
	expr_free(io->size);
}

void defs_free(defs_t *d)
{
	if (!d)
		return;
	for (size_t i = 0; i < d->nconsts; i++) {
		free(d->consts[i].name);
		free(d->consts[i].c);
	}
	free(d->consts);
	for (size_t i = 0; i < d->nioctls; i++)
		ioctl_free(&d->ioctls[i]);
	free(d->ioctls);
	for (size_t i = 0; i < d->nskips; i++) {
		free(d->skips[i].name);
		free(d->skips[i].why);
	}
	free(d->skips);
	free(d);
}

[[gnu::format(printf, 3, 4)]] static bool fail(char *err, size_t n, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	(void)vsnprintf(err, n, fmt, ap);
	va_end(ap);
	return false;
}

static char *join_tokens(char *const *t, size_t n)
{
	size_t len = 1;
	for (size_t i = 0; i < n; i++)
		len += strlen(t[i]) + 1;
	char *s = xrealloc(nullptr, len);
	s[0] = '\0';
	for (size_t i = 0; i < n; i++) {
		if (i)
			strcat(s, " ");
		strcat(s, t[i]);
	}
	return s;
}

[[gnu::format(printf, 2, 3)]] static void add_skip(const site_t *s, const char *fmt, ...)
{
	defs_t *d = s->d;
	for (size_t i = 0; i < d->nskips; i++)
		if (d->skips[i].line == s->line && d->skips[i].hdr == s->hdr &&
		    strcmp(d->skips[i].name, s->m->name) == 0)
			return;
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	(void)vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	skip_t k = { xstrdup(s->m->name), s->hdr, s->line, xstrdup(buf) };
	vec_push(&d->skips, &d->nskips, &d->capskips, sizeof k, &k);
}

/* `c` pasa a ser de defs_t (o se libera). */
static bool add_const(defs_t *d, const char *name, int hdr, unsigned line, const char *tu, cval_t v, char *c, char *err,
                      size_t n)
{
	for (size_t i = 0; i < d->nconsts; i++) {
		const_t *o = &d->consts[i];
		if (strcmp(o->name, name) != 0)
			continue;
		if (o->bits == v.bits && o->uns == v.uns && o->size == v.size) {
			free(c);
			return true;
		}
		fail(err, n, "la macro `%s` tiene valores distintos: %s:%u (%s) vale `%s` y %s:%u (%s) vale `%s`", name,
		     d->headers[o->hdr], o->line, o->tu, o->c, d->headers[hdr], line, tu, c);
		free(c);
		return false;
	}
	const_t k = { xstrdup(name), v.bits, v.uns, v.size, c, hdr, line, tu };
	vec_push(&d->consts, &d->nconsts, &d->capconsts, sizeof k, &k);
	return true;
}

/* ═══ Macros de ioctl ══════════════════════════════════════════════════════════════ */

static const char *const IOC_NAMES[] = { "_IO", "_IOR", "_IOW", "_IOWR", "_IOC" };

/* ¿El cuerpo es exactamente una invocación de _IO*? Devuelve el índice del nombre y el límite. */
static bool ioctl_form(char *const *b, size_t nbody, size_t *lo_out, size_t *hi_out)
{
	size_t lo = 0, hi = nbody;
	while (hi - lo >= 2 && strcmp(b[lo], "(") == 0 && ctok_match_paren(b, lo, hi) == hi - 1) {
		lo++;
		hi--;
	}
	if (hi - lo < 4 || strcmp(b[lo + 1], "(") != 0 || ctok_match_paren(b, lo + 1, hi) != hi - 1)
		return false;
	for (size_t i = 0; i < sizeof IOC_NAMES / sizeof *IOC_NAMES; i++)
		if (strcmp(b[lo], IOC_NAMES[i]) == 0) {
			*lo_out = lo;
			*hi_out = hi;
			return true;
		}
	return false;
}

/* El cuerpo b[0..nbody) es una invocación de _IO* entre lo y hi. false: choca con un ioctl que ya estaba. */
static bool handle_ioctl(cexpr_t *c, const site_t *s, char *const *b, size_t nbody, size_t lo, size_t hi, char *err,
                         size_t errn)
{
	const char *kind = b[lo];
	/* argumentos: se separa por comas de nivel 0 */
	struct {
		size_t from, to;
	} arg[8];
	size_t na = 0, from = lo + 2;
	int depth = 0;
	for (size_t k = lo + 2; k < hi; k++) {
		bool last = k == hi - 1; /* el `)` de cierre */
		if (!last && (strcmp(b[k], "(") == 0 || strcmp(b[k], "[") == 0))
			depth++;
		else if (!last && (strcmp(b[k], ")") == 0 || strcmp(b[k], "]") == 0))
			depth--;
		if (last || (depth == 0 && strcmp(b[k], ",") == 0)) {
			if (na == 8)
				cexpr_fail(c, "`%s` con demasiados argumentos", kind);
			arg[na].from = from;
			arg[na].to = k;
			na++;
			from = k + 1;
		}
	}
	size_t want = strcmp(kind, "_IO") == 0 ? 2 : strcmp(kind, "_IOC") == 0 ? 4 : 3;
	if (na != want)
		cexpr_fail(c, "`%s` con %zu argumentos (esperaba %zu)", kind, na, want);
	for (size_t i = 0; i < na; i++)
		if (arg[i].from == arg[i].to)
			cexpr_fail(c, "argumento vacío en `%s`", kind);
#define ARG(i) (b + arg[i].from), (arg[i].to - arg[i].from)

	expr_t *dir, *type, *nr, *size;
	bool has_arg = false;
	char *arg_c = nullptr, *arg_record = nullptr;
	long long arg_size = 0;
	if (strcmp(kind, "_IOC") == 0) {
		dir = cexpr_eval(c, ARG(0));
		type = cexpr_eval(c, ARG(1));
		nr = cexpr_eval(c, ARG(2));
		size = cexpr_eval(c, ARG(3));
	} else {
		/* dir sale de las macros del kernel (_IOC_NONE/_IOC_READ/_IOC_WRITE), no de un número acá */
		static char *const NONE[] = { (char *)"_IOC_NONE" }, *const RD[] = { (char *)"_IOC_READ" },
				   *const WR[] = { (char *)"_IOC_WRITE" },
				   *const RW[] = { (char *)"_IOC_READ", (char *)"|", (char *)"_IOC_WRITE" };
		if (strcmp(kind, "_IO") == 0)
			dir = cexpr_eval(c, NONE, 1);
		else if (strcmp(kind, "_IOR") == 0)
			dir = cexpr_eval(c, RD, 1);
		else if (strcmp(kind, "_IOW") == 0)
			dir = cexpr_eval(c, WR, 1);
		else
			dir = cexpr_eval(c, RW, 3);
		type = cexpr_eval(c, ARG(0));
		nr = cexpr_eval(c, ARG(1));
		if (strcmp(kind, "_IO") == 0) {
			size = cexpr_int(c, (cval_t){ 0, true, 8 });
		} else {
			cty_t ty;
			cexpr_type(c, ARG(2), kind, &ty);
			size = cexpr_int(c, (cval_t){ (uint64_t)ty.size, true, 8 });
			has_arg = true;
			arg_c = join_tokens(b + arg[2].from, arg[2].to - arg[2].from);
			arg_record = ty.record ? xstrdup(ty.record) : nullptr;
			arg_size = ty.size;
		}
	}
#undef ARG
	/* Los que no tienen parámetros no pueden dejar nada sin plegar; los que sí, árbol. */
	defs_t *d = s->d;
	ioctl_t io = { .name = xstrdup(s->m->name),
		       .hdr = s->hdr,
		       .line = s->line,
		       .macro = xstrdup(kind),
		       .c = join_tokens(b, nbody),
		       .dir = expr_dup(dir),
		       .type = expr_dup(type),
		       .nr = expr_dup(nr),
		       .size = expr_dup(size),
		       .has_arg = has_arg,
		       .arg_c = arg_c,
		       .arg_record = arg_record,
		       .arg_size = arg_size,
		       .tu = s->tu };
	size_t capp = 0;
	for (size_t i = 0; i < s->m->nparams; i++) {
		char *p = xstrdup(s->m->params[i]);
		vec_push(&io.params, &io.nparams, &capp, sizeof p, &p);
	}
	/* Dedupe entre TUs: la misma macro con el mismo contenido se emite una vez. */
	for (size_t i = 0; i < d->nioctls; i++) {
		ioctl_t *o = &d->ioctls[i];
		if (strcmp(o->name, io.name) != 0)
			continue;
		bool same = expr_eq(o->dir, io.dir) && expr_eq(o->type, io.type) && expr_eq(o->nr, io.nr) &&
		            expr_eq(o->size, io.size) && strcmp(o->c, io.c) == 0;
		if (!same)
			fail(err, errn, "el ioctl `%s` tiene definiciones distintas: %s:%u (%s) `%s` y %s:%u (%s) `%s`",
			     io.name, d->headers[o->hdr], o->line, o->tu, o->c, d->headers[io.hdr], io.line, s->tu,
			     io.c);
		ioctl_free(&io);
		return same;
	}
	vec_push(&d->ioctls, &d->nioctls, &d->capioctls, sizeof io, &io);
	return true;
}

/* ¿El cuerpo es exactamente una invocación de una macro con parámetros que a su vez es una
 * invocación de _IO*? Es el patrón de DRM: `#define DRM_IOCTL_MODE_ATOMIC DRM_IOWR(0xBC, struct
 * drm_mode_atomic)` con `#define DRM_IOWR(nr,type) _IOWR(DRM_IOCTL_BASE,nr,type)`. Si lo es, arma
 * en `*out` (tokens prestados, el arreglo es del que llama) el cuerpo con los parámetros
 * sustituidos: `_IOWR(DRM_IOCTL_BASE,0xBC,struct drm_mode_atomic)`. Un solo nivel de envoltorio,
 * sin `#` ni `##`: lo que no encaja se reporta igual que antes. */
static bool ioctl_wrapper(cexpr_t *c, const cmacro_t *m, char ***out, size_t *nout)
{
	char *const *b = m->body;
	size_t lo = 0, hi = m->nbody;
	while (hi - lo >= 2 && strcmp(b[lo], "(") == 0 && ctok_match_paren(b, lo, hi) == hi - 1) {
		lo++;
		hi--;
	}
	if (hi - lo < 3 || !ctok_is_ident(b[lo]) || strcmp(b[lo + 1], "(") != 0 ||
	    ctok_match_paren(b, lo + 1, hi) != hi - 1)
		return false;
	const cmacro_t *w = c->macros ? c->macros->find(c->macros->ctx, b[lo]) : nullptr;
	if (!w || w == m)
		return false;
	if (!w->avail || !w->funclike || w->variadic)
		return false;
	size_t wlo, whi;
	if (!ioctl_form(w->body, w->nbody, &wlo, &whi))
		return false;
	for (size_t k = 0; k < w->nbody; k++)
		if (strcmp(w->body[k], "#") == 0 || strcmp(w->body[k], "##") == 0)
			cexpr_fail(c, "el envoltorio `%s` usa `#` o `##`", w->name);
	/* argumentos de la invocación, por comas de nivel 0 */
	struct {
		size_t from, to;
	} arg[8];
	size_t na = 0, from = lo + 2;
	int depth = 0;
	for (size_t k = lo + 2; k < hi; k++) {
		bool last = k == hi - 1;
		if (!last && (strcmp(b[k], "(") == 0 || strcmp(b[k], "[") == 0))
			depth++;
		else if (!last && (strcmp(b[k], ")") == 0 || strcmp(b[k], "]") == 0))
			depth--;
		if (last || (depth == 0 && strcmp(b[k], ",") == 0)) {
			if (na == 8)
				cexpr_fail(c, "`%s` con demasiados argumentos", w->name);
			arg[na].from = from;
			arg[na].to = k;
			na++;
			from = k + 1;
		}
	}
	if (na != w->nparams)
		cexpr_fail(c, "`%s` con %zu argumentos (esperaba %zu)", w->name, na, w->nparams);
	char **v = nullptr;
	size_t n = 0, cap = 0;
	for (size_t k = 0; k < w->nbody; k++) {
		size_t p = SIZE_MAX;
		for (size_t q = 0; q < w->nparams; q++)
			if (strcmp(w->body[k], w->params[q]) == 0)
				p = q;
		if (p == SIZE_MAX) {
			vec_push(&v, &n, &cap, sizeof *v, &w->body[k]);
			continue;
		}
		if (arg[p].from == arg[p].to) {
			free(v);
			cexpr_fail(c, "argumento vacío en `%s`", w->name);
		}
		for (size_t t = arg[p].from; t < arg[p].to; t++)
			vec_push(&v, &n, &cap, sizeof *v, &b[t]);
	}
	*out = v;
	*nout = n;
	return true;
}

/* ═══ Una macro del header ═════════════════════════════════════════════════════════ */

bool defs_macro(defs_t *d, const cmacro_t *m, int hdr, unsigned line, const char *tu, const cmacros_t *macros,
                const ctypes_t *types, char *err, size_t n)
{
	site_t s = { d, m, hdr, line, tu };
	if (!m->avail) {
		add_skip(&s, "no se pudo leer el cuerpo de la macro");
		return true;
	}
	if (m->nbody == 0) {
		add_skip(&s, "cuerpo vacío");
		return true;
	}
	if (m->variadic) {
		add_skip(&s, "macro variádica");
		return true;
	}
	cexpr_t c;
	cexpr_init(&c, macros, types, (const char *const *)m->params, m->nparams);
	if (setjmp(c.jb)) {
		add_skip(&s, "no evaluable: %s", c.err);
		cexpr_free(&c);
		return true;
	}
	bool ok = true;
	size_t lo, hi;
	char **wb = nullptr;
	size_t nwb = 0;
	if (ioctl_form(m->body, m->nbody, &lo, &hi)) {
		if (strncmp(m->name, "_IO", 3) == 0)
			add_skip(&s, "es la codificación de _IOC, no un ioctl concreto");
		else
			ok = handle_ioctl(&c, &s, m->body, m->nbody, lo, hi, err, n);
	} else if (ioctl_wrapper(&c, m, &wb, &nwb)) {
		/* Se trata como si el cuerpo fuera la invocación de _IO* ya sustituida. El texto C que
		 * se emite (`c`) es el del cuerpo sustituido. */
		cexpr_own(&c, wb); /* lo libera cexpr_free, aun con longjmp */
		if (!wb || !ioctl_form(wb, nwb, &lo, &hi))
			cexpr_fail(&c, "el envoltorio no dejó una invocación de _IO*");
		ok = handle_ioctl(&c, &s, wb, nwb, lo, hi, err, n);
	} else if (m->funclike) {
		add_skip(&s, "macro con parámetros que no es una invocación de _IO/_IOR/_IOW/_IOWR/_IOC");
	} else {
		expr_t *e = cexpr_eval(&c, m->body, m->nbody);
		if (e->k != E_INT)
			cexpr_fail(&c, "el resultado depende de parámetros");
		ok = add_const(d, m->name, hdr, line, tu, cexpr_val(e), join_tokens(m->body, m->nbody), err, n);
	}
	cexpr_free(&c);
	return ok;
}

bool defs_enum(defs_t *d, const char *name, int hdr, unsigned line, const char *tu, cval_t v, char *err, size_t n)
{
	return add_const(d, name, hdr, line, tu, v, xstrdup(name), err, n);
}

void defs_finish(defs_t *d)
{
	size_t w = 0;
	for (size_t i = 0; i < d->nskips; i++) {
		bool done = false;
		for (size_t k = 0; k < d->nconsts && !done; k++)
			done = strcmp(d->consts[k].name, d->skips[i].name) == 0;
		for (size_t k = 0; k < d->nioctls && !done; k++)
			done = strcmp(d->ioctls[k].name, d->skips[i].name) == 0;
		if (done) {
			free(d->skips[i].name);
			free(d->skips[i].why);
		} else {
			d->skips[w++] = d->skips[i];
		}
	}
	d->nskips = w;
}

size_t defs_n_constants(const defs_t *d)
{
	return d->nconsts;
}

size_t defs_n_ioctls(const defs_t *d)
{
	return d->nioctls;
}

size_t defs_n_skipped(const defs_t *d)
{
	return d->nskips;
}

void defs_emit_skipped(const defs_t *d, json_t *j)
{
	json_arr_begin(j, "skipped_macros");
	for (size_t i = 0; i < d->nskips; i++) {
		json_obj_begin(j, nullptr);
		json_str(j, "name", d->skips[i].name);
		json_str(j, "header", d->headers[d->skips[i].hdr]);
		json_int(j, "line", d->skips[i].line);
		json_str(j, "why", d->skips[i].why);
		json_obj_end(j);
	}
	json_arr_end(j);
}

void defs_emit_constants(const defs_t *d, json_t *j)
{
	json_arr_begin(j, "constants");
	for (size_t i = 0; i < d->nconsts; i++) {
		const const_t *k = &d->consts[i];
		json_obj_begin(j, nullptr);
		json_str(j, "name", k->name);
		if (k->uns)
			json_uint(j, "value", k->bits);
		else
			json_int(j, "value", (long long)(int64_t)k->bits);
		json_bool(j, "unsigned", k->uns);
		json_int(j, "size", k->size);
		json_str(j, "c", k->c);
		json_str(j, "header", d->headers[k->hdr]);
		json_int(j, "line", k->line);
		json_obj_end(j);
	}
	json_arr_end(j);
}

void defs_emit_ioctls(const defs_t *d, json_t *j)
{
	json_arr_begin(j, "ioctls");
	for (size_t i = 0; i < d->nioctls; i++) {
		const ioctl_t *k = &d->ioctls[i];
		json_obj_begin(j, nullptr);
		json_str(j, "name", k->name);
		json_str(j, "header", d->headers[k->hdr]);
		json_int(j, "line", k->line);
		json_str(j, "c", k->c);
		json_str(j, "macro", k->macro);
		json_arr_begin(j, "params");
		for (size_t p = 0; p < k->nparams; p++)
			json_str(j, nullptr, k->params[p]);
		json_arr_end(j);
		expr_emit(j, "dir", k->dir);
		expr_emit(j, "type", k->type);
		expr_emit(j, "nr", k->nr);
		expr_emit(j, "size", k->size);
		if (k->has_arg) {
			json_obj_begin(j, "arg");
			json_str(j, "c", k->arg_c);
			if (k->arg_record)
				json_str(j, "record", k->arg_record);
			else
				json_null(j, "record");
			json_int(j, "size", k->arg_size);
			json_obj_end(j);
		} else {
			json_null(j, "arg");
		}
		json_obj_end(j);
	}
	json_arr_end(j);
}
