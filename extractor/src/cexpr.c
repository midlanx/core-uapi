#include "cexpr.h"

#include <ctype.h>
#include <inttypes.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

/* ═══ Valores ══════════════════════════════════════════════════════════════════════
 *
 * Todo valor lleva su tipo C (tamaño y signo) y se opera con las conversiones aritméticas usuales de
 * x86_64 (LP64: int 4, long 8). */

uint64_t cval_norm(uint64_t bits, int size, bool uns)
{
	if (size < 8) {
		uint64_t mask = (1ull << (size * 8)) - 1;
		bits &= mask;
		if (!uns && (bits >> (size * 8 - 1)))
			bits |= ~mask;
	}
	return bits;
}

cval_t cval_conv(cval_t v, int size, bool uns)
{
	return (cval_t){ cval_norm(v.bits, size, uns), uns, size };
}

static cval_t vpromote(cval_t v)
{
	return v.size < 4 ? (cval_t){ v.bits, false, 4 } : v;
}

static cval_t vint(int x)
{
	return (cval_t){ (uint64_t)(int64_t)x, false, 4 };
}

void cval_usual(cval_t *a, cval_t *b)
{
	*a = vpromote(*a);
	*b = vpromote(*b);
	int size = a->size > b->size ? a->size : b->size;
	bool uns;
	if (a->size == b->size)
		uns = a->uns || b->uns;
	else
		uns = a->size > b->size ? a->uns : b->uns;
	*a = cval_conv(*a, size, uns);
	*b = cval_conv(*b, size, uns);
}

[[gnu::format(printf, 3, 4)]] static bool verr(char *err, size_t n, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	(void)vsnprintf(err, n, fmt, ap);
	va_end(ap);
	return false;
}

bool cval_bin(const char *op, cval_t a, cval_t b, cval_t *out, char *err, size_t n)
{
	if (strcmp(op, "<<") == 0 || strcmp(op, ">>") == 0) {
		a = vpromote(a);
		b = vpromote(b);
		*out = (cval_t){ 0, a.uns, a.size };
		if (!b.uns && (int64_t)b.bits < 0)
			return verr(err, n, "desplazamiento negativo en `%s`", op);
		if (b.bits >= (uint64_t)a.size * 8)
			return verr(err, n, "desplazamiento fuera de rango en `%s`", op);
		uint64_t r;
		if (op[0] == '<')
			r = a.bits << b.bits;
		else
			r = a.uns ? a.bits >> b.bits : (uint64_t)((int64_t)a.bits >> b.bits);
		*out = (cval_t){ cval_norm(r, a.size, a.uns), a.uns, a.size };
		return true;
	}
	if (strcmp(op, "&&") == 0) {
		*out = vint(a.bits != 0 && b.bits != 0);
		return true;
	}
	if (strcmp(op, "||") == 0) {
		*out = vint(a.bits != 0 || b.bits != 0);
		return true;
	}
	cval_usual(&a, &b);
	uint64_t x = a.bits, y = b.bits, r;
	int64_t sx = (int64_t)x, sy = (int64_t)y;
	bool u = a.uns;
	if (strcmp(op, "+") == 0)
		r = x + y;
	else if (strcmp(op, "-") == 0)
		r = x - y;
	else if (strcmp(op, "*") == 0)
		r = x * y;
	else if (strcmp(op, "/") == 0 || strcmp(op, "%") == 0) {
		bool div = op[0] == '/';
		*out = (cval_t){ 0, u, a.size };
		if (y == 0)
			return verr(err, n, "división por cero en `%s`", op);
		if (u)
			r = div ? x / y : x % y;
		else if (sy == -1)
			r = div ? (uint64_t)0 - x : 0;
		else
			r = (uint64_t)(div ? sx / sy : sx % sy);
	} else if (strcmp(op, "&") == 0)
		r = x & y;
	else if (strcmp(op, "|") == 0)
		r = x | y;
	else if (strcmp(op, "^") == 0)
		r = x ^ y;
	else {
		bool lt = u ? x < y : sx < sy, eq = x == y;
		if (strcmp(op, "==") == 0)
			*out = vint(eq);
		else if (strcmp(op, "!=") == 0)
			*out = vint(!eq);
		else if (strcmp(op, "<") == 0)
			*out = vint(lt);
		else if (strcmp(op, "<=") == 0)
			*out = vint(lt || eq);
		else if (strcmp(op, ">") == 0)
			*out = vint(!lt && !eq);
		else if (strcmp(op, ">=") == 0)
			*out = vint(!lt);
		else
			return verr(err, n, "operador desconocido `%s`", op);
		return true;
	}
	*out = (cval_t){ cval_norm(r, a.size, u), u, a.size };
	return true;
}

cval_t cval_un(const char *op, cval_t a)
{
	if (op[0] == '!')
		return vint(a.bits == 0);
	a = vpromote(a);
	uint64_t r = op[0] == '-' ? (uint64_t)0 - a.bits : op[0] == '~' ? ~a.bits : a.bits;
	return (cval_t){ cval_norm(r, a.size, a.uns), a.uns, a.size };
}

/* ═══ Literales ════════════════════════════════════════════════════════════════════ */

bool c_int_literal(const char *s, cval_t *out, char *err, size_t n)
{
	const char *q = s;
	int base = 10;
	if (q[0] == '0' && (q[1] == 'x' || q[1] == 'X')) {
		base = 16;
		q += 2;
	} else if (q[0] == '0' && (q[1] == 'b' || q[1] == 'B')) {
		base = 2;
		q += 2;
	} else if (q[0] == '0' && q[1]) {
		base = 8;
		q += 1;
	}
	uint64_t v = 0;
	const char *d = q;
	for (; *q; q++) {
		int dg;
		if (*q >= '0' && *q <= '9')
			dg = *q - '0';
		else if (base == 16 && *q >= 'a' && *q <= 'f')
			dg = *q - 'a' + 10;
		else if (base == 16 && *q >= 'A' && *q <= 'F')
			dg = *q - 'A' + 10;
		else
			break;
		if (dg >= base)
			return verr(err, n, "dígito inválido en el literal `%s`", s);
		if (v > (UINT64_MAX - (uint64_t)dg) / (uint64_t)base)
			return verr(err, n, "el literal `%s` no entra en 64 bits", s);
		v = v * (uint64_t)base + (uint64_t)dg;
	}
	if (q == d && base != 8)
		return verr(err, n, "literal inválido `%s`", s);
	for (const char *k = q; *k; k++)
		if (*k != 'u' && *k != 'U' && *k != 'l' && *k != 'L')
			return verr(err, n, "el literal `%s` no es un entero", s);
	/* El sufijo (C23 6.4.4.1): u o U, y l, L, ll o LL (las dos ele juntas y del mismo caso), en
	 * cualquier orden. */
	int nu = 0, nl = 0;
	if (*q == 'u' || *q == 'U') {
		nu = 1;
		q++;
	}
	if ((q[0] == 'l' && q[1] == 'l') || (q[0] == 'L' && q[1] == 'L')) {
		nl = 2;
		q += 2;
	} else if (*q == 'l' || *q == 'L') {
		nl = 1;
		q++;
	}
	if (!nu && (*q == 'u' || *q == 'U')) {
		nu = 1;
		q++;
	}
	if (*q)
		return verr(err, n, "sufijo inválido en el literal `%s`", s);
	/* Candidatos según C (LP64): int, unsigned int, long, unsigned long. */
	bool dec = base == 10;
	struct {
		int size;
		bool uns;
	} cand[4];
	int nc = 0;
	if (nl == 0 && nu == 0) {
		cand[nc++] = (typeof(cand[0])){ 4, false };
		if (!dec)
			cand[nc++] = (typeof(cand[0])){ 4, true };
		cand[nc++] = (typeof(cand[0])){ 8, false };
		cand[nc++] = (typeof(cand[0])){ 8, true };
	} else if (nl == 0) {
		cand[nc++] = (typeof(cand[0])){ 4, true };
		cand[nc++] = (typeof(cand[0])){ 8, true };
	} else if (nu == 0) {
		cand[nc++] = (typeof(cand[0])){ 8, false };
		cand[nc++] = (typeof(cand[0])){ 8, true };
	} else {
		cand[nc++] = (typeof(cand[0])){ 8, true };
	}
	for (int i = 0; i < nc; i++) {
		uint64_t max = cand[i].size == 4 ? (cand[i].uns ? 0xffffffffull : 0x7fffffffull)
		                                 : (cand[i].uns ? UINT64_MAX : (uint64_t)INT64_MAX);
		if (v <= max) {
			*out = (cval_t){ v, cand[i].uns, cand[i].size };
			return true;
		}
	}
	return verr(err, n, "el literal `%s` no entra en ningún tipo entero", s);
}

/* El valor de un byte como char de x86_64, que tiene signo: 0x80…0xff son negativos. */
static int char_value(unsigned x)
{
	return x >= 0x80 ? (int)x - 0x100 : (int)x;
}

bool c_char_literal(const char *s, cval_t *out, char *err, size_t n)
{
	size_t len = strlen(s);
	if (len < 3 || s[0] != '\'' || s[len - 1] != '\'')
		return verr(err, n, "literal de carácter no soportado `%s`", s);
	const char *q = s + 1;
	int v;
	if (*q != '\\') {
		v = char_value((unsigned char)*q++);
	} else {
		q++;
		switch (*q) {
		case 'n':
			v = '\n';
			q++;
			break;
		case 't':
			v = '\t';
			q++;
			break;
		case 'r':
			v = '\r';
			q++;
			break;
		case 'a':
			v = '\a';
			q++;
			break;
		case 'b':
			v = '\b';
			q++;
			break;
		case 'f':
			v = '\f';
			q++;
			break;
		case 'v':
			v = '\v';
			q++;
			break;
		case '\\':
		case '\'':
		case '"':
		case '?':
			v = char_value((unsigned char)*q++);
			break;
		case 'x': {
			/* Todos los dígitos hexadecimales que siguen (C23 6.4.4.5); el valor tiene que entrar en
			 * un unsigned char, como pide clang ("hex escape sequence out of range"). */
			q++;
			if (!isxdigit((unsigned char)*q))
				return verr(err, n, "escape inválido en `%s`", s);
			unsigned x = 0;
			for (; isxdigit((unsigned char)*q); q++) {
				x = x * 16 + (unsigned)(isdigit((unsigned char)*q) ? *q - '0' : (*q | 0x20) - 'a' + 10);
				if (x > 0xff)
					return verr(err, n, "escape hexadecimal fuera de rango en `%s`", s);
			}
			v = char_value(x);
			break;
		}
		default: {
			/* Hasta tres dígitos octales; \400 y más no entran en un unsigned char. */
			if (*q < '0' || *q > '7')
				return verr(err, n, "escape no soportado en `%s`", s);
			unsigned x = 0;
			for (int k = 0; k < 3 && *q >= '0' && *q <= '7'; k++, q++)
				x = x * 8 + (unsigned)(*q - '0');
			if (x > 0xff)
				return verr(err, n, "escape octal fuera de rango en `%s`", s);
			v = char_value(x);
		}
		}
	}
	if (*q != '\'' || q[1] != '\0')
		return verr(err, n, "literal de carácter multi-carácter `%s`", s);
	*out = vint(v);
	return true;
}

/* ═══ Contexto de evaluación ═══════════════════════════════════════════════════════ */

void cexpr_init(cexpr_t *c, const cmacros_t *macros, const ctypes_t *types, const char *const *params, size_t nparams)
{
	*c = (cexpr_t){ .params = params, .nparams = nparams, .macros = macros, .types = types };
}

void cexpr_fail(cexpr_t *c, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	(void)vsnprintf(c->err, sizeof c->err, fmt, ap);
	va_end(ap);
	longjmp(c->jb, 1);
}

void cexpr_own(cexpr_t *c, void *p)
{
	vec_push(&c->allocs, &c->nal, &c->capal, sizeof p, &p);
}

void *cexpr_alloc(cexpr_t *c, size_t n)
{
	void *p = calloc(1, n);
	if (!p)
		die("%s", "sin memoria");
	cexpr_own(c, p);
	return p;
}

ctoks_t *cexpr_toks(cexpr_t *c)
{
	ctoks_t *t = calloc(1, sizeof *t);
	if (!t)
		die("%s", "sin memoria");
	/* Nunca vacía: el parser puede leer t->v[i] sin mirar si v existe. */
	t->cap = 8;
	t->v = xrealloc(nullptr, t->cap * sizeof(const char *));
	vec_push(&c->tl, &c->ntl, &c->captl, sizeof(ctoks_t *), &t);
	return t;
}

void ctoks_push(ctoks_t *t, const char *s)
{
	vec_push(&t->v, &t->n, &t->cap, sizeof s, &s);
}

void cexpr_free(cexpr_t *c)
{
	for (size_t i = 0; i < c->nal; i++)
		free(c->allocs[i]);
	free(c->allocs);
	for (size_t i = 0; i < c->ntl; i++) {
		free(c->tl[i]->v);
		free(c->tl[i]);
	}
	free(c->tl);
	c->allocs = nullptr;
	c->nal = c->capal = 0;
	c->tl = nullptr;
	c->ntl = c->captl = 0;
}

static bool is_param(const cexpr_t *c, const char *s)
{
	for (size_t i = 0; i < c->nparams; i++)
		if (strcmp(c->params[i], s) == 0)
			return true;
	return false;
}

bool ctok_is_ident(const char *s)
{
	return s && (isalpha((unsigned char)s[0]) || s[0] == '_');
}

size_t ctok_match_paren(char *const *b, size_t i, size_t hi)
{
	int depth = 0;
	for (size_t k = i; k < hi; k++) {
		if (strcmp(b[k], "(") == 0)
			depth++;
		else if (strcmp(b[k], ")") == 0 && --depth == 0)
			return k;
	}
	return SIZE_MAX;
}

static const cmacro_t *macro_find(const cexpr_t *c, const char *name)
{
	return c->macros ? c->macros->find(c->macros->ctx, name) : nullptr;
}

/* ═══ Expansión ════════════════════════════════════════════════════════════════════
 *
 * Sustitución de macros, como texto. Las macros objeto se sustituyen; las de parámetros se expanden con
 * sus argumentos (abajo). Lo que no encaja queda fuera del alcance y se reporta. */

#define EXPAND_MAX_DEPTH 48

static void expand(cexpr_t *c, ctoks_t *out, char *const *in, size_t n, const char **hide, size_t nhide, bool top)
{
	for (size_t i = 0; i < n; i++) {
		const char *s = in[i];
		const cmacro_t *m = nullptr;
		if (ctok_is_ident(s) && !(top && is_param(c, s)))
			m = macro_find(c, s);
		if (!m) {
			ctoks_push(out, s);
			continue;
		}
		bool hidden = false;
		for (size_t h = 0; h < nhide; h++)
			hidden |= strcmp(hide[h], s) == 0;
		if (hidden) {
			ctoks_push(out, s); /* recursiva: queda como identificador y el evaluador la rechaza */
			continue;
		}
		if (!m->avail)
			cexpr_fail(c, "no se puede leer el cuerpo de la macro `%s`", s);
		if (nhide >= EXPAND_MAX_DEPTH)
			cexpr_fail(c, "expansión demasiado profunda en `%s`", s);
		const char *h2[EXPAND_MAX_DEPTH + 1];
		if (nhide)
			memcpy(h2, hide, nhide * sizeof *hide);
		h2[nhide] = s;
		if (!m->funclike) {
			expand(c, out, m->body, m->nbody, h2, nhide + 1, false);
			continue;
		}
		/* Macro con parámetros: como el preprocesador, sólo si sigue un `(`. Cada argumento se
		 * expande antes de sustituirlo, y el resultado se vuelve a recorrer con la macro oculta.
		 * Sin `#` ni `##` ni variádicas: eso se reporta. Ej.: DRM_MODE_PROP_TYPE(n) ((n) << 6). */
		if (i + 1 >= n || strcmp(in[i + 1], "(") != 0) {
			ctoks_push(out, s); /* el nombre solo no se expande; el evaluador lo rechaza si queda */
			continue;
		}
		if (m->variadic)
			cexpr_fail(c, "usa la macro variádica `%s`", s);
		for (size_t k = 0; k < m->nbody; k++)
			if (strcmp(m->body[k], "#") == 0 || strcmp(m->body[k], "##") == 0)
				cexpr_fail(c, "la macro `%s` usa `#` o `##`", s);
		size_t close = ctok_match_paren(in, i + 1, n);
		if (close == SIZE_MAX)
			cexpr_fail(c, "paréntesis sin cerrar en la invocación de `%s`", s);
		ctoks_t *args[16];
		size_t na = 0, from = i + 2;
		int depth = 0;
		for (size_t k = i + 2; k <= close; k++) {
			bool last = k == close;
			if (!last && (strcmp(in[k], "(") == 0 || strcmp(in[k], "[") == 0))
				depth++;
			else if (!last && (strcmp(in[k], ")") == 0 || strcmp(in[k], "]") == 0))
				depth--;
			if (last || (depth == 0 && strcmp(in[k], ",") == 0)) {
				if (na == 16)
					cexpr_fail(c, "`%s` con demasiados argumentos", s);
				args[na] = cexpr_toks(c);
				expand(c, args[na], in + from, k - from, hide, nhide, top);
				na++;
				from = k + 1;
			}
		}
		if (m->nparams == 0 && na == 1 && args[0]->n == 0)
			na = 0; /* `F()` sin parámetros */
		if (na != m->nparams)
			cexpr_fail(c, "`%s` con %zu argumentos (esperaba %zu)", s, na, m->nparams);
		ctoks_t *sub = cexpr_toks(c);
		for (size_t k = 0; k < m->nbody; k++) {
			size_t p = SIZE_MAX;
			for (size_t q = 0; q < m->nparams; q++)
				if (strcmp(m->body[k], m->params[q]) == 0)
					p = q;
			if (p == SIZE_MAX) {
				ctoks_push(sub, m->body[k]);
				continue;
			}
			if (args[p]->n == 0)
				cexpr_fail(c, "argumento vacío en `%s`", s);
			for (size_t t = 0; t < args[p]->n; t++)
				ctoks_push(sub, args[p]->v[t]);
		}
		expand(c, out, (char *const *)sub->v, sub->n, h2, nhide + 1, false);
		i = close;
	}
}

void cexpr_expand(cexpr_t *c, ctoks_t *out, char *const *in, size_t n)
{
	expand(c, out, in, n, nullptr, 0, true);
}

/* ═══ Árbol ════════════════════════════════════════════════════════════════════════ */

static expr_t *enew(cexpr_t *c, int k)
{
	expr_t *e = cexpr_alloc(c, sizeof *e);
	e->k = (typeof(e->k))k;
	return e;
}

expr_t *cexpr_int(cexpr_t *c, cval_t v)
{
	expr_t *e = enew(c, E_INT);
	e->bits = v.bits;
	e->uns = v.uns;
	e->size = v.size;
	return e;
}

cval_t cexpr_val(const expr_t *e)
{
	return (cval_t){ e->bits, e->uns, e->size };
}

static const char *intern_op(cexpr_t *c, const char *s)
{
	static const char *const OPS[] = { "+",  "-",  "*",  "/",  "%", "<<", ">>", "&",  "|", "^",
		                           "&&", "||", "==", "!=", "<", "<=", ">",  ">=", "~", "!" };
	for (size_t i = 0; i < sizeof OPS / sizeof *OPS; i++)
		if (strcmp(OPS[i], s) == 0)
			return OPS[i];
	cexpr_fail(c, "operador no soportado `%s`", s);
}

static expr_t *mk_bin(cexpr_t *c, const char *op, expr_t *l, expr_t *r)
{
	op = intern_op(c, op);
	if (l->k == E_INT && r->k == E_INT) {
		cval_t v;
		char err[CEXPR_ERR_MAX];
		if (!cval_bin(op, cexpr_val(l), cexpr_val(r), &v, err, sizeof err) && c->unevaluated == 0)
			cexpr_fail(c, "%s", err);
		return cexpr_int(c, v);
	}
	expr_t *e = enew(c, E_BIN);
	e->op = op;
	e->l = l;
	e->r = r;
	return e;
}

static expr_t *mk_un(cexpr_t *c, const char *op, expr_t *a)
{
	op = intern_op(c, op);
	if (a->k == E_INT)
		return cexpr_int(c, cval_un(op, cexpr_val(a)));
	expr_t *e = enew(c, E_UN);
	e->op = op;
	e->l = a;
	return e;
}

/* ═══ Parser ═══════════════════════════════════════════════════════════════════════ */

typedef struct {
	cexpr_t *c;
	const char *const *t;
	size_t n, i;
} P;

static const char *peek(const P *p, size_t k)
{
	return p->i + k < p->n ? p->t[p->i + k] : nullptr;
}

static bool accept(P *p, const char *s)
{
	const char *t = peek(p, 0);
	if (t && strcmp(t, s) == 0) {
		p->i++;
		return true;
	}
	return false;
}

static void expect(P *p, const char *s)
{
	if (!accept(p, s)) {
		if (p->i < p->n)
			cexpr_fail(p->c, "se esperaba `%s` y está `%s`", s, p->t[p->i]);
		cexpr_fail(p->c, "se esperaba `%s` y la expresión termina", s);
	}
}

static bool is_tkw(const char *s)
{
	static const char *const K[] = { "int",   "unsigned", "signed", "long",  "short", "char",
		                         "_Bool", "void",     "struct", "union", "const", "volatile" };
	for (size_t i = 0; i < sizeof K / sizeof *K; i++)
		if (strcmp(K[i], s) == 0)
			return true;
	return false;
}

static bool has_typedef(const cexpr_t *c, const char *s)
{
	return c->types && c->types->has_typedef(c->types->ctx, s);
}

static bool is_type_start(const P *p, const char *s)
{
	if (!s)
		return false;
	if (is_tkw(s))
		return true;
	return ctok_is_ident(s) && !is_param(p->c, s) && has_typedef(p->c, s);
}

static expr_t *parse_cond(P *p);
static expr_t *parse_unary(P *p);

/* El tipo que dio el resolvedor, con los mismos mensajes que si lo hubiera calculado el evaluador. */
static void resolved(cexpr_t *c, cty_status_t st, cty_t *ty, const char *what)
{
	if (st == CTY_NO_SIZE)
		cexpr_fail(c, "clang no puede calcular el tamaño de `%s`", what);
	if (st == CTY_UNSUPPORTED)
		cexpr_fail(c, "tipo `%s` no soportado", what);
	if (ty->record) {
		char *r = cexpr_alloc(c, strlen(ty->record) + 1);
		strcpy(r, ty->record);
		ty->record = r;
	}
}

static void parse_type(P *p, cty_t *ty)
{
	cexpr_t *c = p->c;
	*ty = (cty_t){};
	int nlong = 0, nshort = 0, nchar = 0, nint = 0, nbool = 0, nvoid = 0, nuns = 0, nsig = 0;
	bool builtin = false;
	const char *s;
	while ((s = peek(p, 0)) && (strcmp(s, "const") == 0 || strcmp(s, "volatile") == 0))
		p->i++;
	s = peek(p, 0);
	if (!s)
		cexpr_fail(c, "se esperaba un tipo");
	if (strcmp(s, "struct") == 0 || strcmp(s, "union") == 0) {
		const char *tag = peek(p, 1);
		if (!tag || !ctok_is_ident(tag))
			cexpr_fail(c, "`%s` sin nombre", s);
		cty_status_t st = c->types ? c->types->tag_type(c->types->ctx, tag, ty) : CTY_UNKNOWN;
		if (st == CTY_UNKNOWN)
			cexpr_fail(c, "`%s %s` no tiene definición en el TU", s, tag);
		p->i += 2;
		char what[128];
		(void)snprintf(what, sizeof what, "%s %s", s, tag);
		resolved(c, st, ty, what);
		if (ty->record == nullptr) {
			char *r = cexpr_alloc(c, strlen(tag) + 1);
			strcpy(r, tag);
			ty->record = r;
		}
	} else {
		while ((s = peek(p, 0))) {
			if (strcmp(s, "long") == 0)
				nlong++;
			else if (strcmp(s, "short") == 0)
				nshort++;
			else if (strcmp(s, "char") == 0)
				nchar++;
			else if (strcmp(s, "int") == 0)
				nint++;
			else if (strcmp(s, "_Bool") == 0)
				nbool++;
			else if (strcmp(s, "void") == 0)
				nvoid++;
			else if (strcmp(s, "unsigned") == 0)
				nuns++;
			else if (strcmp(s, "signed") == 0)
				nsig++;
			else if (strcmp(s, "const") == 0 || strcmp(s, "volatile") == 0) {
			} else
				break;
			builtin = true;
			p->i++;
		}
		if (builtin) {
			ty->intlike = true;
			ty->uns = nuns > 0;
			if (nvoid) {
				ty->size = 1;
				ty->intlike = false;
			} else if (nbool) {
				ty->size = 1;
				ty->uns = true;
				ty->is_bool = true;
			} else if (nchar)
				ty->size = 1;
			else if (nshort)
				ty->size = 2;
			else if (nlong)
				ty->size = 8;
			else if (nint || nuns || nsig)
				ty->size = 4;
			else
				cexpr_fail(c, "tipo no soportado");
			(void)nsig;
		} else {
			if (!ctok_is_ident(s) || is_param(c, s))
				cexpr_fail(c, "`%s` no es un tipo conocido", s);
			cty_status_t st = c->types ? c->types->typedef_type(c->types->ctx, s, ty) : CTY_UNKNOWN;
			if (st == CTY_UNKNOWN)
				cexpr_fail(c, "`%s` no es un tipo conocido", s);
			p->i++;
			resolved(c, st, ty, s);
		}
	}
	/* punteros */
	bool ptr = false;
	for (;;) {
		s = peek(p, 0);
		if (s && strcmp(s, "*") == 0) {
			p->i++;
			ptr = true;
			*ty = (cty_t){ .size = 8, .uns = true };
		} else if (s && (strcmp(s, "const") == 0 || strcmp(s, "volatile") == 0)) {
			p->i++;
		} else {
			break;
		}
	}
	if (ty->size == 1 && nvoid && !peek(p, 0))
		cexpr_fail(c, "sizeof(void) no tiene sentido");
	/* arreglos T[N] */
	while (accept(p, "[")) {
		expr_t *n = parse_cond(p);
		expect(p, "]");
		if (n->k != E_INT || (!n->uns && (int64_t)n->bits <= 0))
			cexpr_fail(c, "la cantidad del arreglo no es una constante positiva");
		if (nvoid && !ptr)
			cexpr_fail(c, "arreglo de `void`");
		/* El tamaño es un int: un arreglo que no entra falla, no da la vuelta. */
		if (ty->size > 0 && n->bits > (uint64_t)(INT_MAX / ty->size))
			cexpr_fail(c, "el arreglo `[%" PRIu64 "]` es demasiado grande", n->bits);
		ty->size *= (int)n->bits;
		ty->is_bool = false;
		ty->intlike = false;
		ty->is_rec = false;
		ty->record = nullptr;
	}
}

static expr_t *parse_primary(P *p)
{
	cexpr_t *c = p->c;
	if (p->i >= p->n)
		cexpr_fail(c, "la expresión termina antes de tiempo");
	const char *s = p->t[p->i++];
	if (isdigit((unsigned char)s[0]) || s[0] == '\'') {
		cval_t v;
		char err[CEXPR_ERR_MAX];
		bool ok = s[0] == '\'' ? c_char_literal(s, &v, err, sizeof err) : c_int_literal(s, &v, err, sizeof err);
		if (!ok)
			cexpr_fail(c, "%s", err);
		return cexpr_int(c, v);
	}
	if (s[0] == '"')
		cexpr_fail(c, "literal de cadena `%s`", s);
	if (strcmp(s, "(") == 0) {
		expr_t *e = parse_cond(p);
		expect(p, ")");
		return e;
	}
	if (strcmp(s, "sizeof") == 0) {
		expect(p, "(");
		if (!is_type_start(p, peek(p, 0)))
			cexpr_fail(c, "sizeof de una expresión (`%s`) no está soportado", peek(p, 0) ? peek(p, 0) : "");
		cty_t ty;
		parse_type(p, &ty);
		expect(p, ")");
		return cexpr_int(c, (cval_t){ (uint64_t)ty.size, true, 8 });
	}
	if (ctok_is_ident(s)) {
		if (is_param(c, s)) {
			expr_t *e = enew(c, E_PARAM);
			e->name = cexpr_alloc(c, strlen(s) + 1);
			strcpy(e->name, s);
			return e;
		}
		cexpr_fail(c, "identificador desconocido `%s`", s);
	}
	cexpr_fail(c, "token inesperado `%s`", s);
}

static expr_t *parse_unary(P *p)
{
	cexpr_t *c = p->c;
	const char *s = peek(p, 0);
	if (!s)
		cexpr_fail(c, "la expresión termina antes de tiempo");
	if (strcmp(s, "-") == 0 || strcmp(s, "+") == 0 || strcmp(s, "~") == 0 || strcmp(s, "!") == 0) {
		p->i++;
		return mk_un(c, s, parse_unary(p));
	}
	if (strcmp(s, "(") == 0 && is_type_start(p, peek(p, 1))) {
		p->i++;
		cty_t ty;
		parse_type(p, &ty);
		expect(p, ")");
		if (!ty.intlike)
			cexpr_fail(c, "cast a un tipo que no es entero");
		expr_t *e = parse_unary(p);
		if (e->k != E_INT)
			cexpr_fail(c, "cast sobre una expresión con parámetros");
		if (ty.is_bool) /* (_Bool)5 vale 1 (C23 6.3.1.2) */
			return cexpr_int(c, (cval_t){ e->bits != 0, true, 1 });
		return cexpr_int(c, cval_conv(cexpr_val(e), ty.size, ty.uns));
	}
	return parse_primary(p);
}

static int prec_of(const char *op)
{
	static const struct {
		const char *op;
		int prec;
	} B[] = {
		{ "||", 1 }, { "&&", 2 }, { "|", 3 },  { "^", 4 },  { "&", 5 },  { "==", 6 },
		{ "!=", 6 }, { "<", 7 },  { "<=", 7 }, { ">", 7 },  { ">=", 7 }, { "<<", 8 },
		{ ">>", 8 }, { "+", 9 },  { "-", 9 },  { "*", 10 }, { "/", 10 }, { "%", 10 },
	};
	for (size_t i = 0; i < sizeof B / sizeof *B; i++)
		if (strcmp(B[i].op, op) == 0)
			return B[i].prec;
	return 0;
}

static expr_t *parse_bin(P *p, int minprec)
{
	expr_t *l = parse_unary(p);
	for (;;) {
		const char *op = peek(p, 0);
		int pr = op ? prec_of(op) : 0;
		if (pr == 0 || pr < minprec)
			return l;
		p->i++;
		/* `0 && x` y `1 || x`: x no se evalúa (C23 6.5.13 y 6.5.14). Tiene que ser C válido igual,
		 * pero lo que falla al evaluarlo (1/0, un desplazamiento fuera de rango) no corta. */
		bool skip = l->k == E_INT &&
		            ((strcmp(op, "&&") == 0 && l->bits == 0) || (strcmp(op, "||") == 0 && l->bits != 0));
		p->c->unevaluated += skip;
		expr_t *r = parse_bin(p, pr + 1);
		p->c->unevaluated -= skip;
		l = mk_bin(p->c, op, l, r);
	}
}

static expr_t *parse_cond(P *p)
{
	expr_t *cnd = parse_bin(p, 1);
	if (!accept(p, "?"))
		return cnd;
	/* Sólo se evalúa la rama que elige la condición (C23 6.5.15); el tipo sale de las dos. */
	bool known = cnd->k == E_INT;
	p->c->unevaluated += known && !cnd->bits;
	expr_t *a = parse_cond(p);
	p->c->unevaluated -= known && !cnd->bits;
	expect(p, ":");
	p->c->unevaluated += known && cnd->bits;
	expr_t *b = parse_cond(p);
	p->c->unevaluated -= known && cnd->bits;
	if (cnd->k != E_INT || a->k != E_INT || b->k != E_INT)
		cexpr_fail(p->c, "operador ?: con parámetros");
	cval_t x = cexpr_val(a), y = cexpr_val(b);
	cval_usual(&x, &y);
	return cexpr_int(p->c, cnd->bits ? x : y);
}

expr_t *cexpr_eval(cexpr_t *c, char *const *in, size_t n)
{
	ctoks_t *ex = cexpr_toks(c);
	cexpr_expand(c, ex, in, n);
	P p = { c, ex->v, ex->n, 0 };
	expr_t *e = parse_cond(&p);
	if (p.i < p.n)
		cexpr_fail(c, "sobra `%s` después de la expresión", p.t[p.i]);
	return e;
}

void cexpr_type(cexpr_t *c, char *const *in, size_t n, const char *kind, cty_t *out)
{
	ctoks_t *ex = cexpr_toks(c);
	cexpr_expand(c, ex, in, n);
	P p = { c, ex->v, ex->n, 0 };
	if (!is_type_start(&p, peek(&p, 0)))
		cexpr_fail(c, "el tercer argumento de `%s` no es un tipo: `%s`", kind, peek(&p, 0) ? peek(&p, 0) : "");
	parse_type(&p, out);
	if (p.i < p.n)
		cexpr_fail(c, "sobra `%s` después del tipo", p.t[p.i]);
}

/* ═══ Copia persistente de un árbol, comparación y JSON ════════════════════════════ */

expr_t *expr_dup(const expr_t *e)
{
	if (!e)
		return nullptr;
	expr_t *d = calloc(1, sizeof *d);
	if (!d)
		die("%s", "sin memoria");
	*d = *e;
	if (e->name)
		d->name = xstrdup(e->name);
	d->l = expr_dup(e->l);
	d->r = expr_dup(e->r);
	return d;
}

bool expr_eq(const expr_t *a, const expr_t *b)
{
	if (a->k != b->k)
		return false;
	switch (a->k) {
	case E_INT:
		return a->bits == b->bits && a->uns == b->uns && a->size == b->size;
	case E_PARAM:
		return strcmp(a->name, b->name) == 0;
	case E_UN:
		return strcmp(a->op, b->op) == 0 && expr_eq(a->l, b->l);
	case E_BIN:
		return strcmp(a->op, b->op) == 0 && expr_eq(a->l, b->l) && expr_eq(a->r, b->r);
	}
	return false;
}

void expr_emit(json_t *j, const char *key, const expr_t *e)
{
	json_obj_begin(j, key);
	switch (e->k) {
	case E_INT:
		if (e->uns)
			json_uint(j, "int", e->bits);
		else
			json_int(j, "int", (long long)(int64_t)e->bits);
		break;
	case E_PARAM:
		json_str(j, "param", e->name);
		break;
	case E_UN:
		json_str(j, "op", e->op);
		expr_emit(j, "a", e->l);
		break;
	case E_BIN:
		json_str(j, "op", e->op);
		expr_emit(j, "l", e->l);
		expr_emit(j, "r", e->r);
		break;
	}
	json_obj_end(j);
}

void expr_free(expr_t *e)
{
	if (!e)
		return;
	expr_free(e->l);
	expr_free(e->r);
	free(e->name);
	free(e);
}
