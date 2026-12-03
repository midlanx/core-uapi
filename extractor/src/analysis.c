#include "analysis.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

/* El máximo de vueltas de la propagación: con más, el análisis falla. */
#define AN_MAX_ITER 100

struct analysis {
	an_model_t m;
};

static char *cxdup(CXString s)
{
	char *d = xstrdup(clang_getCString(s));
	clang_disposeString(s);
	return d;
}

/* ── Recolección ───────────────────────────────────────────────────────────── */

#define WALK_MAX_DEPTH 512

typedef struct {
	CXCursor expr;
	bool guarded;
} ret_t;

typedef struct {
	CXCursor var;
	CXCursor rhs;
} assign_t;

typedef struct {
	an_model_t *m;
	size_t fidx;
	int nparams;
	CXCursor params[AN_MAX_PARAMS];
	CXCursor stack[WALK_MAX_DEPTH]; /* ancestros del nodo actual (libclang no los da) */
	int depth;
	/* Los retornos y las asignaciones de la función, con sus cursores: al terminar el cuerpo se
	 * traducen al grafo del modelo. */
	ret_t *rets;
	size_t nrets, caprets;
	assign_t *assigns;
	size_t nassigns, capassigns;
	CXCursor *vars; /* las variables distintas que reciben asignaciones, por índice del modelo */
	size_t nvars, capvars;
	int *assign_var; /* la variable de cada asignación */
	bool *var_seen;  /* la variable ya está en `pending` (o ya se tradujo) */
	int *pending;    /* variables alcanzadas desde un return, todavía sin traducir */
	size_t npending;
} bodyctx_t;

static an_func_t *cur_func(bodyctx_t *ctx)
{
	return an_at(ctx->m, ctx->fidx);
}

static int param_index(const bodyctx_t *ctx, CXCursor ref)
{
	for (int i = 0; i < ctx->nparams; i++)
		if (clang_equalCursors(ctx->params[i], ref))
			return i;
	return -1;
}

typedef struct {
	CXCursor found;
	bool ok;
} single_t;

static enum CXChildVisitResult first_child(CXCursor c, CXCursor parent, CXClientData d)
{
	(void)parent;
	single_t *s = d;
	if (s->ok) {
		s->ok = false; /* más de un hijo */
		return CXChildVisit_Break;
	}
	s->found = c;
	s->ok = true;
	return CXChildVisit_Continue;
}

/* Si el argumento es (con paréntesis/casts implícitos o explícitos) un parámetro del
 * llamador, devuelve su índice. Si es otra expresión, -1. */
static int arg_param(const bodyctx_t *ctx, CXCursor e)
{
	for (int guard = 0; guard < 32; guard++) {
		enum CXCursorKind k = clang_getCursorKind(e);
		if (k == CXCursor_DeclRefExpr) {
			CXCursor ref = clang_getCursorReferenced(e);
			return clang_getCursorKind(ref) == CXCursor_ParmDecl ? param_index(ctx, ref) : -1;
		}
		if (k != CXCursor_UnexposedExpr && k != CXCursor_ParenExpr && k != CXCursor_CStyleCastExpr)
			return -1;
		single_t s = { .ok = false };
		clang_visitChildren(e, first_child, &s);
		if (!s.ok)
			return -1;
		e = s.found;
	}
	return -1;
}

static enum CXChildVisitResult mark_hidden(CXCursor c, CXCursor parent, CXClientData d)
{
	(void)parent;
	bodyctx_t *ctx = d;
	if (clang_getCursorKind(c) == CXCursor_DeclRefExpr) {
		CXCursor ref = clang_getCursorReferenced(c);
		int p = clang_getCursorKind(ref) == CXCursor_ParmDecl ? param_index(ctx, ref) : -1;
		an_cast_to_ptr(cur_func(ctx), p);
	}
	return CXChildVisit_Recurse;
}

/* ── Utilidades sobre el AST ───────────────────────────────────────────────── */

typedef struct {
	int want, seen;
	CXCursor found;
} nth_t;

static enum CXChildVisitResult nth_child_cb(CXCursor c, CXCursor parent, CXClientData d)
{
	(void)parent;
	nth_t *n = d;
	if (n->seen++ == n->want) {
		n->found = c;
		return CXChildVisit_Break;
	}
	return CXChildVisit_Continue;
}

static CXCursor child_at(CXCursor c, int i)
{
	nth_t n = { .want = i, .found = clang_getNullCursor() };
	clang_visitChildren(c, nth_child_cb, &n);
	return n.found;
}

/* Atraviesa paréntesis y casts (implícitos o explícitos) de un solo hijo. */
static CXCursor unwrap(CXCursor e)
{
	for (int guard = 0; guard < 32 && !clang_Cursor_isNull(e); guard++) {
		enum CXCursorKind k = clang_getCursorKind(e);
		if (k != CXCursor_UnexposedExpr && k != CXCursor_ParenExpr && k != CXCursor_CStyleCastExpr)
			return e;
		single_t s = { .ok = false };
		clang_visitChildren(e, first_child, &s);
		if (!s.ok)
			return e;
		e = s.found;
	}
	return e;
}

typedef struct {
	CXCursor decl;
	bool hit;
	const char *callee;
} refctx_t;

static enum CXChildVisitResult refers_cb(CXCursor c, CXCursor parent, CXClientData d)
{
	(void)parent;
	refctx_t *r = d;
	if (clang_getCursorKind(c) == CXCursor_DeclRefExpr &&
	    clang_equalCursors(clang_getCursorReferenced(c), r->decl)) {
		r->hit = true;
		return CXChildVisit_Break;
	}
	return CXChildVisit_Recurse;
}

static bool refers_to(CXCursor tree, CXCursor decl)
{
	refctx_t r = { .decl = decl };
	clang_visitChildren(tree, refers_cb, &r);
	return r.hit;
}

/* Un acceso a campo `v.f` o `v->f` cuya base es una variable: devuelve la variable y el campo. */
static bool member_of_var(CXCursor e, CXCursor *var, CXCursor *field)
{
	e = unwrap(e);
	if (clang_getCursorKind(e) != CXCursor_MemberRefExpr)
		return false;
	CXCursor base = unwrap(child_at(e, 0));
	if (clang_getCursorKind(base) != CXCursor_DeclRefExpr)
		return false;
	*var = clang_getCursorReferenced(base);
	*field = clang_getCursorReferenced(e);
	return clang_getCursorKind(*var) == CXCursor_VarDecl;
}

typedef struct {
	CXCursor var, field;
	bool hit;
} memberctx_t;

static enum CXChildVisitResult refers_member_cb(CXCursor c, CXCursor parent, CXClientData d)
{
	(void)parent;
	memberctx_t *m = d;
	CXCursor var, field;
	if (member_of_var(c, &var, &field) && clang_equalCursors(var, m->var) && clang_equalCursors(field, m->field)) {
		m->hit = true;
		return CXChildVisit_Break;
	}
	return CXChildVisit_Recurse;
}

/* ¿`tree` lee el mismo campo de la misma variable? (`if (fdf.err) return fdf.err;`) */
static bool refers_to_member(CXCursor tree, CXCursor var, CXCursor field)
{
	memberctx_t m = { .var = var, .field = field };
	refers_member_cb(tree, clang_getNullCursor(), &m); /* la condición misma puede ser el campo */
	if (!m.hit)
		clang_visitChildren(tree, refers_member_cb, &m);
	return m.hit;
}

static enum CXChildVisitResult calls_cb(CXCursor c, CXCursor parent, CXClientData d)
{
	(void)parent;
	refctx_t *r = d;
	if (clang_getCursorKind(c) == CXCursor_CallExpr) {
		CXString s = clang_getCursorSpelling(clang_getCursorReferenced(c));
		bool hit = strcmp(clang_getCString(s), r->callee) == 0;
		clang_disposeString(s);
		if (hit) {
			r->hit = true;
			return CXChildVisit_Break;
		}
	}
	return CXChildVisit_Recurse;
}

static bool calls(CXCursor tree, const char *callee)
{
	refctx_t r = { .callee = callee };
	clang_visitChildren(tree, calls_cb, &r);
	return r.hit;
}

static void body_visit(bodyctx_t *ctx, CXCursor c)
{
	switch (clang_getCursorKind(c)) {
	case CXCursor_CallExpr: {
		CXCursor callee = clang_getCursorReferenced(c);
		if (clang_Cursor_isNull(callee) || clang_getCursorKind(callee) != CXCursor_FunctionDecl)
			break; /* llamada por puntero a función: el destino no se conoce estáticamente */
		char *name = cxdup(clang_getCursorSpelling(callee));
		int nargs = clang_Cursor_getNumArguments(c);
		if (nargs > AN_MAX_PARAMS)
			nargs = AN_MAX_PARAMS;
		int argparam[AN_MAX_PARAMS];
		for (int i = 0; i < nargs; i++)
			argparam[i] = arg_param(ctx, clang_Cursor_getArgument(c, (unsigned)i));
		an_call(cur_func(ctx), name, nargs, argparam);
		free(name);
		break;
	}
	case CXCursor_CStyleCastExpr: {
		CXType t = clang_getCanonicalType(clang_getCursorType(c));
		if (t.kind == CXType_Pointer)
			clang_visitChildren(c, mark_hidden, ctx);
		break;
	}
	default:
		break;
	}
}

#define GROW(arr, n, cap)                                               \
	do {                                                            \
		if ((n) == (cap)) {                                     \
			(cap) = (cap) ? (cap) * 2 : 8;                  \
			(arr) = xrealloc((arr), (cap) * sizeof *(arr)); \
		}                                                       \
	} while (0)

/* Registra returns y asignaciones a variables locales (para seguir el valor de retorno). */
static void track_value(bodyctx_t *ctx, CXCursor c)
{
	switch (clang_getCursorKind(c)) {
	case CXCursor_ReturnStmt: {
		CXCursor e = child_at(c, 0);
		if (clang_Cursor_isNull(e))
			break; /* return; sin valor */
		bool guarded = false;
		CXCursor v = unwrap(e);
		CXCursor mvar, mfield;
		bool is_var = clang_getCursorKind(v) == CXCursor_DeclRefExpr;
		bool is_member = !is_var && member_of_var(v, &mvar, &mfield);
		if (is_var || is_member) {
			CXCursor decl = is_var ? clang_getCursorReferenced(v) : clang_getNullCursor();
			/* El `if` más cercano: si su condición prueba el mismo valor que se devuelve
			 * (`if (err) return err;`, `if (fd < 0) return fd;`, y con un campo,
			 * `if (fdf.err) return fdf.err;` de FD_PREPARE en el kernel 7.x), es la rama
			 * de error. */
			for (int k = ctx->depth - 1; k >= 0; k--) {
				if (clang_getCursorKind(ctx->stack[k]) == CXCursor_IfStmt) {
					CXCursor cond = child_at(ctx->stack[k], 0);
					guarded = is_var ? refers_to(cond, decl) : refers_to_member(cond, mvar, mfield);
					break;
				}
			}
		}
		GROW(ctx->rets, ctx->nrets, ctx->caprets);
		ctx->rets[ctx->nrets++] = (ret_t){ .expr = e, .guarded = guarded };
		break;
	}
	case CXCursor_VarDecl: {
		/* El inicializador es el último hijo que es una expresión. */
		CXCursor init = clang_getNullCursor();
		for (int i = 0;; i++) {
			CXCursor ch = child_at(c, i);
			if (clang_Cursor_isNull(ch))
				break;
			if (clang_isExpression(clang_getCursorKind(ch)))
				init = ch;
		}
		if (!clang_Cursor_isNull(init)) {
			GROW(ctx->assigns, ctx->nassigns, ctx->capassigns);
			ctx->assigns[ctx->nassigns++] = (assign_t){ .var = c, .rhs = init };
		}
		break;
	}
	case CXCursor_BinaryOperator:
		if (clang_getCursorBinaryOperatorKind(c) == CXBinaryOperator_Assign) {
			CXCursor lhs = unwrap(child_at(c, 0));
			if (clang_getCursorKind(lhs) == CXCursor_DeclRefExpr) {
				CXCursor var = clang_getCursorReferenced(lhs);
				if (clang_getCursorKind(var) == CXCursor_VarDecl) {
					GROW(ctx->assigns, ctx->nassigns, ctx->capassigns);
					ctx->assigns[ctx->nassigns++] = (assign_t){ .var = var, .rhs = child_at(c, 1) };
				}
			}
		}
		break;
	default:
		break;
	}
}

static void walk(bodyctx_t *ctx, CXCursor c);

static enum CXChildVisitResult walk_cb(CXCursor c, CXCursor parent, CXClientData d)
{
	(void)parent;
	walk(d, c);
	return CXChildVisit_Continue;
}

/* Recorrido propio con pila de ancestros. */
static void walk(bodyctx_t *ctx, CXCursor c)
{
	body_visit(ctx, c);
	track_value(ctx, c);
	if (ctx->depth == WALK_MAX_DEPTH) {
		(void)fprintf(stderr, "FALLA: AST más profundo que %d niveles\n", WALK_MAX_DEPTH);
		exit(1);
	}
	ctx->stack[ctx->depth++] = c;
	clang_visitChildren(c, walk_cb, ctx);
	ctx->depth--;
}

/* ── De los cursores al grafo de retornos ──────────────────────────────────── */

static int var_index(const bodyctx_t *ctx, CXCursor var)
{
	for (size_t i = 0; i < ctx->nvars; i++)
		if (clang_equalCursors(ctx->vars[i], var))
			return (int)i;
	return -1;
}

/* Una expresión que se devuelve (o que se asigna a una variable que se devuelve), como nodo. */
static int translate(bodyctx_t *ctx, CXCursor e)
{
	an_func_t *f = cur_func(ctx);
	if (clang_Cursor_isNull(e))
		return -1;
	e = unwrap(e);
	switch (clang_getCursorKind(e)) {
	case CXCursor_IntegerLiteral:
	case CXCursor_UnaryOperator: {
		CXEvalResult ev = clang_Cursor_Evaluate(e);
		unsigned r = AN_OTHER;
		if (ev && clang_EvalResult_getKind(ev) == CXEval_Int)
			r = clang_EvalResult_getAsLongLong(ev) < 0 ? AN_ERR : AN_OTHER;
		if (ev)
			clang_EvalResult_dispose(ev);
		return an_leaf(f, r);
	}
	case CXCursor_CallExpr: {
		char *name = cxdup(clang_getCursorSpelling(clang_getCursorReferenced(e)));
		int n = an_callnode(f, name);
		free(name);
		return n;
	}
	case CXCursor_StmtExpr:
		/* FD_ADD / fd_publish: un bloque ({ ... fd_install(...) ... }) devuelve el fd. */
		return an_leaf(f, calls(e, "fd_install") ? AN_FD : AN_OTHER);
	case CXCursor_ConditionalOperator: {
		int a = translate(ctx, child_at(e, 1));
		int b = translate(ctx, child_at(e, 2));
		return an_cond(cur_func(ctx), a, b);
	}
	case CXCursor_DeclRefExpr: {
		CXCursor var = clang_getCursorReferenced(e);
		if (clang_getCursorKind(var) != CXCursor_VarDecl)
			return an_leaf(f, AN_OTHER); /* un parámetro u otra cosa */
		int idx = var_index(ctx, var);
		if (idx >= 0 && !ctx->var_seen[idx]) {
			ctx->var_seen[idx] = true;
			ctx->pending[ctx->npending++] = idx;
		}
		return an_varnode(f, idx);
	}
	default:
		return an_leaf(f, AN_OTHER);
	}
}

/* Sólo se traduce lo que alcanza un `return`: clang evalúa los literales de lo que se traduce. */
static void translate_values(bodyctx_t *ctx)
{
	ctx->assign_var = xrealloc(ctx->assign_var, (ctx->nassigns ? ctx->nassigns : 1) * sizeof *ctx->assign_var);
	for (size_t i = 0; i < ctx->nassigns; i++) {
		int v = var_index(ctx, ctx->assigns[i].var);
		if (v < 0) {
			GROW(ctx->vars, ctx->nvars, ctx->capvars);
			v = (int)ctx->nvars++;
			ctx->vars[v] = ctx->assigns[i].var;
			an_newvar(cur_func(ctx));
		}
		ctx->assign_var[i] = v;
	}
	size_t nv = ctx->nvars ? ctx->nvars : 1;
	ctx->var_seen = xrealloc(ctx->var_seen, nv * sizeof *ctx->var_seen);
	memset(ctx->var_seen, 0, nv * sizeof *ctx->var_seen);
	ctx->pending = xrealloc(ctx->pending, nv * sizeof *ctx->pending);
	ctx->npending = 0;
	for (size_t i = 0; i < ctx->nrets; i++) {
		int n = ctx->rets[i].guarded ? -1 : translate(ctx, ctx->rets[i].expr);
		an_ret(cur_func(ctx), n, ctx->rets[i].guarded);
	}
	while (ctx->npending) {
		int v = ctx->pending[--ctx->npending];
		for (size_t i = 0; i < ctx->nassigns; i++)
			if (ctx->assign_var[i] == v)
				an_assign(cur_func(ctx), v, translate(ctx, ctx->assigns[i].rhs));
	}
}

static enum CXChildVisitResult top_visit(CXCursor c, CXCursor parent, CXClientData d)
{
	(void)parent;
	bodyctx_t *ctx = d;
	if (clang_getCursorKind(c) != CXCursor_FunctionDecl || !clang_isCursorDefinition(c))
		return CXChildVisit_Continue;

	char *name = cxdup(clang_getCursorSpelling(c));
	int n = clang_Cursor_getNumArguments(c);
	ctx->nparams = n < 0 ? 0 : (n > AN_MAX_PARAMS ? AN_MAX_PARAMS : n);
	bool is_ptr[AN_MAX_PARAMS] = {};
	for (int i = 0; i < ctx->nparams; i++) {
		ctx->params[i] = clang_Cursor_getArgument(c, (unsigned)i);
		CXType pt = clang_getCanonicalType(clang_getCursorType(ctx->params[i]));
		is_ptr[i] = pt.kind == CXType_Pointer;
	}
	ctx->fidx = an_func(ctx->m, name, ctx->nparams, is_ptr);
	free(name);
	ctx->depth = 0;
	ctx->nrets = ctx->nassigns = ctx->nvars = 0;
	clang_visitChildren(c, walk_cb, ctx);
	translate_values(ctx);
	return CXChildVisit_Continue;
}

analysis_t *analysis_run(CXTranslationUnit tu)
{
	analysis_t *a = calloc(1, sizeof *a);
	/* ~16 KB de pila de ancestros: en el heap, no en el stack. */
	bodyctx_t *ctx = calloc(1, sizeof *ctx);
	if (!a || !ctx)
		die("%s", "sin memoria");
	ctx->m = &a->m;
	clang_visitChildren(clang_getTranslationUnitCursor(tu), top_visit, ctx);
	free(ctx->rets);
	free(ctx->assigns);
	free(ctx->vars);
	free(ctx->assign_var);
	free(ctx->var_seen);
	free(ctx->pending);
	free(ctx);
	char err[256];
	if (!an_solve(&a->m, AN_MAX_ITER, err, sizeof err)) {
		(void)fprintf(stderr, "FALLA: %s\n", err);
		analysis_free(a);
		return nullptr;
	}
	return a;
}

const summary_t *analysis_summary(const analysis_t *a, const char *fn)
{
	return an_summary(&a->m, fn);
}

size_t analysis_functions(const analysis_t *a)
{
	return a->m.nfuncs;
}

int analysis_iterations(const analysis_t *a)
{
	return a->m.iterations;
}

void analysis_free(analysis_t *a)
{
	if (!a)
		return;
	an_model_free(&a->m);
	free(a);
}
