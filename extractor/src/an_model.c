#include "an_model.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

/* ── Sumideros: funciones del kernel cuyo significado se conoce ─────────────────
 * Es la única "lista escrita a mano" del análisis. Se ancla en funciones del kernel
 * que llevan años sin cambiar de nombre. Si una desaparece, la cobertura del IR baja
 * y se nota en el manifiesto (no se degrada en silencio).
 */
typedef struct {
	const char *fn;
	int arg; /* índice del argumento afectado; -1 si es efecto de la función */
	unsigned flags;
} sink_t;

static const sink_t SINKS[] = {
	{ "copy_from_user", 1, PF_IN },
	{ "_copy_from_user", 1, PF_IN },
	{ "copy_to_user", 0, PF_OUT },
	{ "_copy_to_user", 0, PF_OUT },
	{ "copy_struct_from_user", 2, PF_IN },
	{ "clear_user", 0, PF_OUT },
	{ "import_iovec", 1, PF_IN }, /* lee el array de iovec del usuario */
	{ "import_single_range", 1, PF_IN },
	{ "strncpy_from_user", 1, PF_IN | PF_STRING },
	{ "strndup_user", 0, PF_IN | PF_STRING },
	{ "getname", 0, PF_IN | PF_STRING },
	{ "getname_flags", 0, PF_IN | PF_STRING },
	{ "getname_uflags", 0, PF_IN | PF_STRING },
	{ "getname_maybe_null", 0, PF_IN | PF_STRING },
	{ "user_path_at", 1, PF_IN | PF_STRING },
	{ "fdget", 0, PF_FD_BORROW },
	{ "fdget_raw", 0, PF_FD_BORROW },
	{ "fdget_pos", 0, PF_FD_BORROW },
	{ "fget", 0, PF_FD_BORROW },
	{ "fget_raw", 0, PF_FD_BORROW },
	{ "file_close_fd", 0, PF_FD_CONSUME },
	{ "close_fd", 0, PF_FD_CONSUME },
};

static const char *const FD_CREATORS[] = { "get_unused_fd_flags", "fd_install" };

/* Funciones externas cuyo VALOR DE RETORNO es un fd nuevo (o un error negativo). */
static const char *const FD_RETURNERS[] = {
	"get_unused_fd_flags",
	"anon_inode_getfd",
	"anon_inode_getfd_secure",
	"receive_fd",
};
/* Funciones cuyo valor de retorno es un código de error. */
static const char *const ERR_RETURNERS[] = { "PTR_ERR" };

static bool in_list(const char *const *l, size_t n, const char *s)
{
	for (size_t i = 0; i < n; i++)
		if (strcmp(l[i], s) == 0)
			return true;
	return false;
}
#define IN(list, s) in_list((list), sizeof(list) / sizeof((list)[0]), (s))

static const sink_t *sink_find(const char *fn)
{
	for (size_t i = 0; i < sizeof SINKS / sizeof SINKS[0]; i++)
		if (strcmp(SINKS[i].fn, fn) == 0)
			return &SINKS[i];
	return nullptr;
}

/* ── El modelo ─────────────────────────────────────────────────────────────── */

#define GROW(arr, n, cap)                                               \
	do {                                                            \
		if ((n) == (cap)) {                                     \
			(cap) = (cap) ? (cap) * 2 : 8;                  \
			(arr) = xrealloc((arr), (cap) * sizeof *(arr)); \
		}                                                       \
	} while (0)

size_t an_func(an_model_t *m, const char *name, int nparams, const bool *param_is_ptr)
{
	if (m->nfuncs == m->capfuncs) {
		m->capfuncs = m->capfuncs ? m->capfuncs * 2 : 1024;
		m->funcs = xrealloc(m->funcs, m->capfuncs * sizeof *m->funcs);
	}
	size_t idx = m->nfuncs++;
	an_func_t *f = &m->funcs[idx];
	*f = (an_func_t){ .name = xstrdup(name) };
	f->nparams = nparams < 0 ? 0 : (nparams > AN_MAX_PARAMS ? AN_MAX_PARAMS : nparams);
	for (int i = 0; i < f->nparams; i++)
		f->param_is_ptr[i] = param_is_ptr[i];
	return idx;
}

an_func_t *an_at(an_model_t *m, size_t i)
{
	return &m->funcs[i];
}

static void evidence(summary_t *s, int p, const char *fn)
{
	if (p >= 0 && p < AN_MAX_PARAMS && !s->evidence[p])
		s->evidence[p] = xstrdup(fn);
}

void an_call(an_func_t *f, const char *callee, int nargs, const int *argparam)
{
	if (nargs > AN_MAX_PARAMS)
		nargs = AN_MAX_PARAMS;
	const sink_t *sk = sink_find(callee);
	bool creator = IN(FD_CREATORS, callee);
	if (creator) {
		f->s.creates_fd = true;
		if (!f->s.creates_evidence)
			f->s.creates_evidence = xstrdup(callee);
	}
	if (sk && sk->arg >= 0 && sk->arg < nargs) {
		int p = argparam[sk->arg];
		if (p >= 0) {
			f->s.flags[p] |= sk->flags;
			evidence(&f->s, p, callee);
		}
	}
	if (sk || creator)
		return; /* sumidero: no se propaga a través de su cuerpo */
	GROW(f->calls, f->ncalls, f->capcalls);
	an_call_t *k = &f->calls[f->ncalls++];
	*k = (an_call_t){ .callee = xstrdup(callee), .callee_idx = -1, .nargs = nargs };
	for (int i = 0; i < nargs; i++)
		k->argparam[i] = argparam[i];
}

void an_cast_to_ptr(an_func_t *f, int p)
{
	if (p >= 0 && !f->param_is_ptr[p]) {
		f->s.flags[p] |= PF_HIDDEN_PTR;
		evidence(&f->s, p, "cast a puntero");
	}
}

static int node(an_func_t *f, an_vnode_t v)
{
	GROW(f->nodes, f->nnodes, f->capnodes);
	f->nodes[f->nnodes] = v;
	return (int)f->nnodes++;
}

int an_leaf(an_func_t *f, unsigned cls)
{
	return node(f, (an_vnode_t){ .k = AN_V_LEAF, .leaf = cls, .a = -1, .b = -1, .var = -1 });
}

int an_callnode(an_func_t *f, const char *callee)
{
	return node(f, (an_vnode_t){ .k = AN_V_CALL, .callee = xstrdup(callee), .a = -1, .b = -1, .var = -1 });
}

int an_cond(an_func_t *f, int a, int b)
{
	return node(f, (an_vnode_t){ .k = AN_V_COND, .a = a, .b = b, .var = -1 });
}

int an_varnode(an_func_t *f, int var)
{
	return node(f, (an_vnode_t){ .k = AN_V_VAR, .a = -1, .b = -1, .var = var });
}

int an_newvar(an_func_t *f)
{
	GROW(f->vars, f->nvars, f->capvars);
	f->vars[f->nvars] = (an_var_t){};
	return (int)f->nvars++;
}

void an_assign(an_func_t *f, int var, int n)
{
	an_var_t *v = &f->vars[var];
	GROW(v->rhs, v->n, v->cap);
	v->rhs[v->n++] = n;
}

void an_ret(an_func_t *f, int n, bool guarded)
{
	GROW(f->rets, f->nrets, f->caprets);
	f->rets[f->nrets++] = (an_ret_t){ .node = n, .guarded = guarded };
}

/* ── Índice por nombre ─────────────────────────────────────────────────────── */

static size_t hash(const char *s)
{
	size_t h = 1469598103934665603u;
	for (; *s; s++)
		h = (h ^ (unsigned char)*s) * 1099511628211u;
	return h;
}

static int lookup(const an_model_t *m, const char *name)
{
	if (!m->nslots)
		return -1;
	for (size_t i = hash(name) % m->nslots;; i = (i + 1) % m->nslots) {
		int v = m->slots[i];
		if (v < 0)
			return -1;
		if (strcmp(m->funcs[v].name, name) == 0)
			return v;
	}
}

static void index_build(an_model_t *m)
{
	m->nslots = m->nfuncs * 2 + 1;
	if (m->nfuncs > SIZE_MAX / 4 || m->nslots == 0)
		die("%s", "demasiadas funciones");
	m->slots = xrealloc(m->slots, m->nslots * sizeof *m->slots);
	for (size_t i = 0; i < m->nslots; i++)
		m->slots[i] = -1;
	for (size_t f = 0; f < m->nfuncs; f++) {
		size_t i = hash(m->funcs[f].name) % m->nslots;
		while (m->slots[i] >= 0)
			i = (i + 1) % m->nslots;
		m->slots[i] = (int)f;
	}
}

/* ── Clasificación del valor de retorno ────────────────────────────────────── */

static unsigned classify_call(const an_model_t *m, const char *name)
{
	if (IN(FD_RETURNERS, name))
		return AN_FD;
	if (IN(ERR_RETURNERS, name))
		return AN_ERR;
	int idx = lookup(m, name);
	if (idx >= 0) {
		const summary_t *g = &m->funcs[idx].s;
		unsigned r = (g->ret_fd ? AN_FD : 0) | (g->ret_other ? AN_OTHER : 0);
		return r ? r : AN_ERR; /* solo devuelve errores (o todavía no se sabe) */
	}
	return AN_OTHER; /* función externa desconocida */
}

static unsigned classify(const an_model_t *m, const an_func_t *f, int n, int depth)
{
	if (depth > 8 || n < 0)
		return AN_OTHER;
	const an_vnode_t *v = &f->nodes[n];
	switch (v->k) {
	case AN_V_LEAF:
		return v->leaf;
	case AN_V_CALL:
		return classify_call(m, v->callee);
	case AN_V_COND:
		return classify(m, f, v->a, depth + 1) | classify(m, f, v->b, depth + 1);
	case AN_V_VAR: {
		unsigned r = 0;
		if (v->var >= 0)
			for (size_t i = 0; i < f->vars[v->var].n; i++)
				r |= classify(m, f, f->vars[v->var].rhs[i], depth + 1);
		return r ? r : AN_OTHER;
	}
	}
	return AN_OTHER;
}

/* ── Propagación hasta punto fijo ──────────────────────────────────────────── */

bool an_solve(an_model_t *m, int max_iter, char *err, size_t n)
{
	index_build(m);
	for (size_t i = 0; i < m->nfuncs; i++)
		for (size_t k = 0; k < m->funcs[i].ncalls; k++)
			m->funcs[i].calls[k].callee_idx = lookup(m, m->funcs[i].calls[k].callee);

	bool changed = true;
	while (changed && m->iterations < max_iter) {
		changed = false;
		m->iterations++;
		for (size_t i = 0; i < m->nfuncs; i++) {
			an_func_t *f = &m->funcs[i];
			for (size_t k = 0; k < f->ncalls; k++) {
				an_call_t *c = &f->calls[k];
				if (c->callee_idx < 0 || (size_t)c->callee_idx == i)
					continue;
				const an_func_t *g = &m->funcs[c->callee_idx];
				if (g->s.creates_fd && !f->s.creates_fd) {
					f->s.creates_fd = true;
					f->s.creates_evidence = xstrdup(g->name);
					changed = true;
				}
				for (int arg = 0; arg < c->nargs && arg < g->nparams; arg++) {
					int p = c->argparam[arg];
					if (p < 0)
						continue;
					unsigned add = g->s.flags[arg];
					/* Un entero que el callee recibe como puntero también es "oculto". */
					if (!f->param_is_ptr[p] && g->param_is_ptr[arg])
						add |= PF_HIDDEN_PTR;
					if (add & ~f->s.flags[p]) {
						f->s.flags[p] |= add;
						evidence(&f->s, p, g->name);
						changed = true;
					}
				}
			}
		}
	}
	if (changed) {
		(void)snprintf(err, n, "el análisis no convergió en %d iteraciones", max_iter);
		return false;
	}

	/* Valor de retorno: punto fijo sobre la clasificación de cada `return`. Es monótono
	 * (los bits solo se agregan), así que converge. */
	changed = true;
	for (int it = 0; changed && it < max_iter; it++) {
		changed = false;
		for (size_t i = 0; i < m->nfuncs; i++) {
			an_func_t *f = &m->funcs[i];
			bool fd = false, other = false;
			for (size_t k = 0; k < f->nrets; k++) {
				unsigned c = f->rets[k].guarded ? AN_ERR : classify(m, f, f->rets[k].node, 0);
				fd |= (c & AN_FD) != 0;
				other |= (c & AN_OTHER) != 0;
			}
			if (fd != f->s.ret_fd || other != f->s.ret_other) {
				f->s.ret_fd = fd;
				f->s.ret_other = other;
				changed = true;
			}
		}
	}
	if (changed) {
		(void)snprintf(err, n, "la clasificación del retorno no convergió");
		return false;
	}
	return true;
}

const summary_t *an_summary(const an_model_t *m, const char *fn)
{
	int i = lookup(m, fn);
	return i < 0 ? nullptr : &m->funcs[i].s;
}

void an_model_free(an_model_t *m)
{
	for (size_t i = 0; i < m->nfuncs; i++) {
		an_func_t *f = &m->funcs[i];
		for (size_t k = 0; k < f->ncalls; k++)
			free(f->calls[k].callee);
		free(f->calls);
		for (size_t k = 0; k < f->nnodes; k++)
			free(f->nodes[k].callee);
		free(f->nodes);
		for (size_t k = 0; k < f->nvars; k++)
			free(f->vars[k].rhs);
		free(f->vars);
		free(f->rets);
		free(f->name);
		for (int p = 0; p < AN_MAX_PARAMS; p++)
			free(f->s.evidence[p]);
		free(f->s.creates_evidence);
	}
	free(m->funcs);
	free(m->slots);
	*m = (an_model_t){};
}
