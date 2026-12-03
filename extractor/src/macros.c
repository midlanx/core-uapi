#include "macros.h"

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "defs.h"
#include "types.h"
#include "util.h"

/* ═══ Estado global (sobrevive a los TUs) ═══════════════════════════════════════════ */

static const manifest_t *g_man;
static char g_root[PATH_MAX];
static bool *g_hdr_seen;
static defs_t *g_defs;

/* ═══ Estado del TU en curso ═══════════════════════════════════════════════════════ */

typedef struct {
	cmacro_t cm; /* lo que ve el evaluador; name, funclike y lo que llena macro_load */
	char *name;
	CXCursor cur;
	int hdr; /* índice en `header` del manifiesto, o -1 */
	unsigned line;
	bool loaded;
	char **all; /* todos los tokens, dueños de sus cadenas */
	size_t nall, capall;
	char **params; /* dups */
	size_t nparams, capparams;
} macro_t;

typedef struct {
	char *name;
	CXCursor cur;
} named_t;

typedef struct {
	CXFile f;
	int idx;
} fcache_t;

static struct {
	CXTranslationUnit tu;
	const char *label;
	macro_t *m;
	size_t nm, capm;
	size_t *htab;
	size_t hcap;
	named_t *tdefs;
	size_t ntd, captd;
	named_t *tags;
	size_t ntag, captag;
	fcache_t *fc;
	size_t nfc, capfc;
	char *record; /* el tag que devolvió el resolvedor en la última llamada */
} T;

static char *cxdup(CXString s)
{
	char *d = xstrdup(clang_getCString(s));
	clang_disposeString(s);
	return d;
}

static const char *rel(const char *path)
{
	size_t n = strlen(g_root);
	if (strncmp(path, g_root, n) == 0 && path[n] == '/')
		return path + n + 1;
	return path;
}

/* Índice de `header` del manifiesto al que corresponde un archivo, o -1. Se cachea por CXFile. */
static int hdr_of_file(CXFile f)
{
	if (!f)
		return -1;
	for (size_t i = 0; i < T.nfc; i++)
		if (T.fc[i].f == f)
			return T.fc[i].idx;
	char *name = cxdup(clang_getFileName(f));
	char real[PATH_MAX];
	int idx = -1;
	if (name[0] && realpath(name, real))
		idx = manifest_header_index(g_man, rel(real));
	free(name);
	fcache_t e = { f, idx };
	vec_push(&T.fc, &T.nfc, &T.capfc, sizeof e, &e);
	return idx;
}

static int hdr_of_cursor(CXCursor c, unsigned *line)
{
	CXFile f;
	unsigned l;
	clang_getSpellingLocation(clang_getCursorLocation(c), &f, &l, nullptr, nullptr);
	if (line)
		*line = l;
	return hdr_of_file(f);
}

/* ═══ La tabla de macros ═══════════════════════════════════════════════════════════ */

/* Los tokens se piden a clang una sola vez, la primera vez que alguien los necesita. */
static void macro_load(macro_t *m)
{
	if (m->loaded)
		return;
	m->loaded = true;
	CXToken *toks;
	unsigned n;
	clang_tokenize(T.tu, clang_getCursorExtent(m->cur), &toks, &n);
	for (unsigned i = 0; i < n; i++) {
		if (clang_getTokenKind(toks[i]) == CXToken_Comment)
			continue;
		char *s = cxdup(clang_getTokenSpelling(T.tu, toks[i]));
		vec_push(&m->all, &m->nall, &m->capall, sizeof s, &s);
	}
	clang_disposeTokens(T.tu, toks, n);
	char **v = m->all;
	size_t nv = m->nall, i = 1;
	if (nv == 0 || strcmp(v[0], m->name) != 0)
		return; /* p. ej. una macro de la línea de comandos: no se puede leer */
	if (m->cm.funclike) {
		if (i >= nv || strcmp(v[i], "(") != 0)
			return;
		i++;
		bool ok = false;
		while (i < nv) {
			if (strcmp(v[i], ")") == 0) {
				ok = true;
				i++;
				break;
			}
			if (strcmp(v[i], ",") != 0) {
				if (strcmp(v[i], "...") == 0) {
					m->cm.variadic = true;
				} else if (ctok_is_ident(v[i])) {
					char *p = xstrdup(v[i]);
					vec_push(&m->params, &m->nparams, &m->capparams, sizeof p, &p);
				} else {
					break;
				}
			}
			i++;
		}
		m->cm.params = m->params;
		m->cm.nparams = m->nparams;
		if (!ok)
			return;
	}
	m->cm.avail = true;
	m->cm.body = v + i;
	m->cm.nbody = nv - i;
}

static void macro_free(macro_t *m)
{
	for (size_t i = 0; i < m->nall; i++)
		free(m->all[i]);
	free(m->all);
	for (size_t i = 0; i < m->nparams; i++)
		free(m->params[i]);
	free(m->params);
	free(m->name);
}

static uint64_t hash_str(const char *s)
{
	uint64_t h = 1469598103934665603ull;
	for (; *s; s++)
		h = (h ^ (unsigned char)*s) * 1099511628211ull;
	return h;
}

static void htab_build(void)
{
	T.hcap = 64;
	while (T.hcap < T.nm * 2 + 16)
		T.hcap *= 2;
	T.htab = xrealloc(T.htab, T.hcap * sizeof *T.htab);
	for (size_t i = 0; i < T.hcap; i++)
		T.htab[i] = SIZE_MAX;
	for (size_t i = 0; i < T.nm; i++) {
		size_t s = hash_str(T.m[i].name) & (T.hcap - 1);
		while (T.htab[s] != SIZE_MAX && strcmp(T.m[T.htab[s]].name, T.m[i].name) != 0)
			s = (s + 1) & (T.hcap - 1);
		T.htab[s] = i; /* la definición más tardía gana */
	}
}

static const cmacro_t *macro_find(void *ctx, const char *name)
{
	(void)ctx;
	size_t s = hash_str(name) & (T.hcap - 1);
	while (T.htab[s] != SIZE_MAX) {
		macro_t *m = &T.m[T.htab[s]];
		if (strcmp(m->name, name) == 0) {
			macro_load(m);
			return &m->cm;
		}
		s = (s + 1) & (T.hcap - 1);
	}
	return nullptr;
}

static const cmacros_t MACROS = { .find = macro_find };

/* ═══ El resolvedor de tipos ═══════════════════════════════════════════════════════ */

static named_t *named_find(named_t *v, size_t n, const char *name)
{
	for (size_t i = 0; i < n; i++)
		if (strcmp(v[i].name, name) == 0)
			return &v[i];
	return nullptr;
}

static bool kind_unsigned(CXType t)
{
	switch (t.kind) {
	case CXType_Bool:
	case CXType_Char_U:
	case CXType_UChar:
	case CXType_UShort:
	case CXType_UInt:
	case CXType_ULong:
	case CXType_ULongLong:
	case CXType_UInt128:
		return true;
	default:
		return false;
	}
}

/* Un tipo de clang (typedef o struct) → tamaño y signo. El tamaño lo calcula el compilador. */
static cty_status_t ty_from_cx(CXType t, cty_t *out)
{
	CXType canon = clang_getCanonicalType(t);
	long long sz = clang_Type_getSizeOf(canon);
	if (sz <= 0)
		return CTY_NO_SIZE;
	*out = (cty_t){ .size = (int)sz };
	switch (canon.kind) {
	case CXType_Bool:
	case CXType_Char_U:
	case CXType_UChar:
	case CXType_UShort:
	case CXType_UInt:
	case CXType_ULong:
	case CXType_ULongLong:
	case CXType_UInt128:
		out->uns = true;
		out->intlike = true;
		out->is_bool = canon.kind == CXType_Bool;
		break;
	case CXType_Char_S:
	case CXType_SChar:
	case CXType_Short:
	case CXType_Int:
	case CXType_Long:
	case CXType_LongLong:
	case CXType_Int128:
		out->intlike = true;
		break;
	case CXType_Enum:
		out->uns = kind_unsigned(clang_getEnumDeclIntegerType(clang_getTypeDeclaration(canon)));
		out->intlike = true;
		break;
	case CXType_Record: {
		char *s = cxdup(clang_getCursorSpelling(clang_getTypeDeclaration(canon)));
		out->is_rec = true;
		free(T.record);
		T.record = nullptr;
		if (s[0] && !strstr(s, "(unnamed") && !strstr(s, "(anonymous"))
			T.record = s;
		else
			free(s);
		out->record = T.record;
		break;
	}
	case CXType_Pointer:
		out->uns = true;
		break;
	case CXType_ConstantArray:
		break;
	default:
		return CTY_UNSUPPORTED;
	}
	return CTY_OK;
}

static bool has_typedef(void *ctx, const char *name)
{
	(void)ctx;
	return named_find(T.tdefs, T.ntd, name) != nullptr;
}

static cty_status_t typedef_type(void *ctx, const char *name, cty_t *out)
{
	(void)ctx;
	named_t *d = named_find(T.tdefs, T.ntd, name);
	return d ? ty_from_cx(clang_getTypedefDeclUnderlyingType(d->cur), out) : CTY_UNKNOWN;
}

static cty_status_t tag_type(void *ctx, const char *tag, cty_t *out)
{
	(void)ctx;
	named_t *d = named_find(T.tags, T.ntag, tag);
	return d ? ty_from_cx(clang_getCursorType(d->cur), out) : CTY_UNKNOWN;
}

static const ctypes_t TYPES = { .has_typedef = has_typedef, .typedef_type = typedef_type, .tag_type = tag_type };

/* ═══ Una macro del header ═════════════════════════════════════════════════════════ */

static void handle_macro(macro_t *m)
{
	if (manifest_excluded(g_man, m->name))
		return;
	macro_load(m);
	char err[2048];
	if (!defs_macro(g_defs, &m->cm, m->hdr, m->line, T.label, &MACROS, &TYPES, err, sizeof err))
		dief("%s", err);
}

/* ═══ Enumeradores ═════════════════════════════════════════════════════════════════ */

/* Los enumeradores de un `enum` de un header del manifiesto son constantes como las de #define: hay
 * UAPI que las define así (membarrier.h: `enum membarrier_cmd`). El valor lo da clang; el tamaño y
 * el signo, el tipo entero del enum. El texto en C es el nombre mismo, así la comparación con clang lo
 * compila igual que una macro. */
typedef struct {
	int hdr;
	int size;
	bool uns;
} enum_ctx_t;

static enum CXChildVisitResult enum_cb(CXCursor c, CXCursor parent, CXClientData d)
{
	(void)parent;
	const enum_ctx_t *e = d;
	if (clang_getCursorKind(c) != CXCursor_EnumConstantDecl)
		return CXChildVisit_Continue;
	char *name = cxdup(clang_getCursorSpelling(c));
	unsigned line;
	hdr_of_cursor(c, &line);
	if (!manifest_excluded(g_man, name)) {
		uint64_t bits = e->uns ? (uint64_t)clang_getEnumConstantDeclUnsignedValue(c)
		                       : (uint64_t)clang_getEnumConstantDeclValue(c);
		cval_t v = { cval_norm(bits, e->size, e->uns), e->uns, e->size };
		char err[2048];
		if (!defs_enum(g_defs, name, e->hdr, line, T.label, v, err, sizeof err))
			dief("%s", err);
	}
	free(name);
	return CXChildVisit_Continue;
}

/* ═══ Recorrido del TU ═════════════════════════════════════════════════════════════ */

static enum CXChildVisitResult scan_cb(CXCursor c, CXCursor parent, CXClientData d)
{
	(void)parent;
	(void)d;
	switch (clang_getCursorKind(c)) {
	case CXCursor_MacroDefinition: {
		if (clang_Cursor_isMacroBuiltin(c))
			break;
		macro_t m = { .name = cxdup(clang_getCursorSpelling(c)), .cur = c };
		m.cm.name = m.name;
		m.cm.funclike = clang_Cursor_isMacroFunctionLike(c);
		m.hdr = hdr_of_cursor(c, &m.line);
		if (m.hdr >= 0)
			g_hdr_seen[m.hdr] = true;
		vec_push(&T.m, &T.nm, &T.capm, sizeof m, &m);
		break;
	}
	case CXCursor_InclusionDirective: {
		int h = hdr_of_file(clang_getIncludedFile(c));
		if (h >= 0)
			g_hdr_seen[h] = true;
		break;
	}
	case CXCursor_EnumDecl: {
		if (!clang_isCursorDefinition(c))
			break;
		int h = hdr_of_cursor(c, nullptr);
		if (h < 0)
			break;
		CXType it = clang_getEnumDeclIntegerType(c);
		enum CXTypeKind k = clang_getCanonicalType(it).kind;
		bool uns = k == CXType_UInt || k == CXType_ULong || k == CXType_ULongLong || k == CXType_UShort ||
		           k == CXType_UChar;
		enum_ctx_t e = { h, (int)clang_Type_getSizeOf(it), uns };
		clang_visitChildren(c, enum_cb, &e);
		break;
	}
	case CXCursor_TypedefDecl: {
		named_t n = { cxdup(clang_getCursorSpelling(c)), c };
		vec_push(&T.tdefs, &T.ntd, &T.captd, sizeof n, &n);
		break;
	}
	case CXCursor_StructDecl:
	case CXCursor_UnionDecl: {
		if (!clang_isCursorDefinition(c))
			break;
		CXString sp = clang_getCursorSpelling(c);
		const char *s = clang_getCString(sp);
		bool named = s[0] && !clang_Cursor_isAnonymous(c) && !clang_Cursor_isAnonymousRecordDecl(c);
		if (named) {
			named_t n = { xstrdup(s), c };
			vec_push(&T.tags, &T.ntag, &T.captag, sizeof n, &n);
			/* tipos de los headers del manifiesto: struct/union con definición y con nombre */
			if (hdr_of_cursor(c, nullptr) >= 0 && !manifest_excluded(g_man, s))
				records_add_decl(c, g_root);
		}
		clang_disposeString(sp);
		break;
	}
	default:
		break;
	}
	return CXChildVisit_Continue;
}

void macros_init(const manifest_t *m, const char *kernel_root)
{
	g_man = m;
	if (snprintf(g_root, sizeof g_root, "%s", kernel_root) >= (int)sizeof g_root)
		die("ruta demasiado larga: %s", kernel_root);
	g_hdr_seen = calloc(m->header.n ? m->header.n : 1, sizeof *g_hdr_seen);
	if (!g_hdr_seen)
		die("%s", "sin memoria");
	g_defs = defs_new((const char *const *)m->header.v);
}

void macros_tu_load(CXTranslationUnit tu, const char *label)
{
	T.tu = tu;
	T.label = label;
	clang_visitChildren(clang_getTranslationUnitCursor(tu), scan_cb, nullptr);
	htab_build();
}

const cmacros_t *macros_tu_macros(void)
{
	return &MACROS;
}

const ctypes_t *macros_tu_types(void)
{
	return &TYPES;
}

void macros_tu_free(void)
{
	for (size_t i = 0; i < T.nm; i++)
		macro_free(&T.m[i]);
	for (size_t i = 0; i < T.ntd; i++)
		free(T.tdefs[i].name);
	for (size_t i = 0; i < T.ntag; i++)
		free(T.tags[i].name);
	free(T.m);
	free(T.htab);
	free(T.tdefs);
	free(T.tags);
	free(T.fc);
	free(T.record);
	T = (typeof(T)){};
}

void macros_scan_tu(CXTranslationUnit tu, const char *label)
{
	macros_tu_load(tu, label);
	for (size_t i = 0; i < T.nm; i++)
		if (T.m[i].hdr >= 0)
			handle_macro(&T.m[i]);
	(void)fprintf(stderr, "    %-34s %5zu macros · %zu constantes · %zu ioctls acumulados\n", "", T.nm,
	              defs_n_constants(g_defs), defs_n_ioctls(g_defs));
	macros_tu_free();
}

static bool excl_cb(const char *tag, void *ctx)
{
	return manifest_excluded(ctx, tag);
}

void macros_finish(void)
{
	for (size_t i = 0; i < g_man->header.n; i++)
		if (!g_hdr_seen[i])
			dief("el header `%s` del manifiesto no aparece en ningún TU (ni `src` ni `tu`)",
			     g_man->header.v[i]);
	char msg[512];
	if (records_find_excluded(excl_cb, (void *)g_man, msg, sizeof msg))
		dief("%s", msg);
	defs_finish(g_defs);
}

size_t macros_n_constants(void)
{
	return defs_n_constants(g_defs);
}

size_t macros_n_ioctls(void)
{
	return defs_n_ioctls(g_defs);
}

size_t macros_n_skipped(void)
{
	return defs_n_skipped(g_defs);
}

void macros_emit_skipped(json_t *j)
{
	defs_emit_skipped(g_defs, j);
}

void macros_emit_constants(json_t *j)
{
	defs_emit_constants(g_defs, j);
}

void macros_emit_ioctls(json_t *j)
{
	defs_emit_ioctls(g_defs, j);
}
