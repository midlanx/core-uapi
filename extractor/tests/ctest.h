/* ctest.h — lo que arman a mano las pruebas del evaluador: listas de tokens, una tabla de macros y un
 * resolvedor de tipos (las dos interfaces de cexpr.h), sin libclang. */
#pragma once
#include <stdlib.h>
#include <string.h>

#include "cexpr.h"

/* Una lista de tokens desde un texto con los tokens separados por espacios: "1 << 31". */
typedef struct {
	char **v;
	size_t n;
} toks_t;

[[maybe_unused]] static toks_t tk(const char *src)
{
	toks_t t = { calloc(strlen(src) + 1, sizeof(char *)), 0 };
	char *buf = strdup(src);
	for (char *s = strtok(buf, " "); s; s = strtok(nullptr, " "))
		t.v[t.n++] = strdup(s);
	free(buf);
	return t;
}

[[maybe_unused]] static void tk_free(toks_t *t)
{
	for (size_t i = 0; i < t->n; i++)
		free(t->v[i]);
	free(t->v);
}

/* ── La tabla de macros ── */

typedef struct {
	const char *name;
	const char *params; /* nullptr: macro objeto; "": con paréntesis y sin parámetros; "a b": sus parámetros */
	const char *body;
	bool variadic;
	bool unavailable; /* no se pudo leer el cuerpo */
} mdef_t;

typedef struct {
	cmacro_t *m;
	toks_t *p, *b;
	size_t n;
	cmacros_t iface;
} mtab_t;

static const cmacro_t *mtab_find(void *ctx, const char *name)
{
	const mtab_t *t = ctx;
	for (size_t i = 0; i < t->n; i++)
		if (strcmp(t->m[i].name, name) == 0)
			return &t->m[i];
	return nullptr;
}

[[maybe_unused]] static void mtab_init(mtab_t *t, const mdef_t *d, size_t n)
{
	*t = (mtab_t){ .m = calloc(n + 1, sizeof *t->m),
		       .p = calloc(n + 1, sizeof *t->p),
		       .b = calloc(n + 1, sizeof *t->b),
		       .n = n };
	for (size_t i = 0; i < n; i++) {
		t->p[i] = tk(d[i].params ? d[i].params : "");
		t->b[i] = tk(d[i].body);
		t->m[i] = (cmacro_t){ .name = d[i].name,
			              .funclike = d[i].params != nullptr,
			              .avail = !d[i].unavailable,
			              .variadic = d[i].variadic,
			              .params = t->p[i].v,
			              .nparams = t->p[i].n,
			              .body = t->b[i].v,
			              .nbody = t->b[i].n };
	}
	t->iface = (cmacros_t){ .ctx = t, .find = mtab_find };
}

[[maybe_unused]] static void mtab_free(mtab_t *t)
{
	for (size_t i = 0; i < t->n; i++) {
		tk_free(&t->p[i]);
		tk_free(&t->b[i]);
	}
	free(t->m);
	free(t->p);
	free(t->b);
}

/* ── El resolvedor de tipos: los typedefs y los tags de un TU de mentira ── */

typedef struct {
	const char *name;
	cty_status_t st;
	cty_t ty;
} tdef_t;

static const tdef_t TYPEDEFS[] = {
	{ "u8", CTY_OK, { .size = 1, .uns = true, .intlike = true } },
	{ "s32", CTY_OK, { .size = 4, .intlike = true } },
	{ "u64", CTY_OK, { .size = 8, .uns = true, .intlike = true } },
	{ "bool_t", CTY_OK, { .size = 1, .uns = true, .intlike = true, .is_bool = true } },
	{ "xs_t", CTY_OK, { .size = 16, .is_rec = true, .record = "x" } }, /* typedef struct x xs_t */
	{ "anon_t", CTY_OK, { .size = 12, .is_rec = true } },              /* typedef struct { … } anon_t */
	{ "arr_t", CTY_OK, { .size = 32 } },                               /* typedef int arr_t[8] */
	{ "inc_t", CTY_NO_SIZE, {} },                                      /* typedef struct inc inc_t */
	{ "fp_t", CTY_UNSUPPORTED, {} },                                   /* typedef double fp_t */
};

static const tdef_t TAGS[] = {
	{ "x", CTY_OK, { .size = 16, .is_rec = true, .record = "x" } },
	{ "big", CTY_OK, { .size = 1 << 20, .is_rec = true, .record = "big" } },
	{ "inc", CTY_NO_SIZE, {} },
};

static const tdef_t *tfind(const tdef_t *v, size_t n, const char *name)
{
	for (size_t i = 0; i < n; i++)
		if (strcmp(v[i].name, name) == 0)
			return &v[i];
	return nullptr;
}

static bool t_has_typedef(void *ctx, const char *name)
{
	(void)ctx;
	return tfind(TYPEDEFS, sizeof TYPEDEFS / sizeof *TYPEDEFS, name) != nullptr;
}

static cty_status_t t_lookup(const tdef_t *d, cty_t *out)
{
	if (!d)
		return CTY_UNKNOWN;
	*out = d->ty;
	return d->st;
}

static cty_status_t t_typedef(void *ctx, const char *name, cty_t *out)
{
	(void)ctx;
	return t_lookup(tfind(TYPEDEFS, sizeof TYPEDEFS / sizeof *TYPEDEFS, name), out);
}

static cty_status_t t_tag(void *ctx, const char *tag, cty_t *out)
{
	(void)ctx;
	return t_lookup(tfind(TAGS, sizeof TAGS / sizeof *TAGS, tag), out);
}

[[maybe_unused]] static const ctypes_t TEST_TYPES = { .has_typedef = t_has_typedef,
	                                              .typedef_type = t_typedef,
	                                              .tag_type = t_tag };

/* ── Evaluar ── */

/* Evalúa `src` (tokens separados por espacios) como expresión completa. false con el motivo en err si
 * no se puede, o si el resultado depende de parámetros. */
[[maybe_unused]] static bool eval_with(const char *src, const cmacros_t *macros, const ctypes_t *types,
                                       const char *const *params, size_t nparams, cval_t *out, char *err, size_t n)
{
	toks_t t = tk(src);
	cexpr_t c;
	cexpr_init(&c, macros, types, params, nparams);
	bool res = false;
	if (setjmp(c.jb)) {
		(void)snprintf(err, n, "%s", c.err);
	} else {
		expr_t *e = cexpr_eval(&c, t.v, t.n);
		if (e->k == E_INT) {
			*out = cexpr_val(e);
			res = true;
		} else {
			(void)snprintf(err, n, "depende de parámetros");
		}
	}
	cexpr_free(&c);
	tk_free(&t);
	return res;
}

/* Une los tokens de la expansión de `src` con espacios. El texto es del que llama (free). */
[[maybe_unused]] static char *expand_str(const char *src, const cmacros_t *macros, char *err, size_t n)
{
	toks_t t = tk(src);
	cexpr_t c;
	cexpr_init(&c, macros, nullptr, nullptr, 0);
	char *res = nullptr;
	if (setjmp(c.jb)) {
		(void)snprintf(err, n, "%s", c.err);
	} else {
		ctoks_t *out = cexpr_toks(&c);
		cexpr_expand(&c, out, t.v, t.n);
		size_t len = 1;
		for (size_t i = 0; i < out->n; i++)
			len += strlen(out->v[i]) + 1;
		res = calloc(1, len);
		for (size_t i = 0; i < out->n; i++) {
			if (i)
				strcat(res, " ");
			strcat(res, out->v[i]);
		}
	}
	cexpr_free(&c);
	tk_free(&t);
	return res;
}
