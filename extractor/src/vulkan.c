/* midland-vk-extract — extractor de Vulkan (PoC 12a): vulkan_core.h → IR "midland-vk/1".
 *
 * Es el modo Vulkan del generador: el mismo libclang y los mismos descriptores de tipo que el
 * extractor del kernel (types.c: layouts calculados por el compilador), pero la fuente es un solo
 * header de C y no el árbol de Kbuild. Lo que emite lo acota un manifiesto (directivas `vk_*`,
 * ver manifest/midland-vk.manifest):
 *   vk_struct   structs/unions con layout (más los que alcanzan por campos y punteros)
 *   vk_typedef  alias de tipo: handles, enteros, enums, VkFlags…
 *   vk_const    enumeradores y macros enteras (evaluadas por clang sobre el header)
 *   vk_pfn      typedefs PFN_* sueltos (p. ej. PFN_vkVoidFunction)
 *   vk_global_fn / vk_instance_fn / vk_device_fn   funciones de la tabla de despacho, por nivel
 *
 * Regla del proyecto: si un ancla falta, falla con mensaje; nunca emite menos en silencio.
 */
#include <clang-c/Index.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "json.h"
#include "manifest.h"
#include "types.h"
#include "util.h"

typedef struct {
	char *name;
	CXCursor cur;
} named_t;

typedef struct {
	named_t *v;
	size_t n, cap;
} nvec_t;

typedef struct {
	char *name, *enum_name;
	long long sval;
	unsigned long long uval;
	bool is_unsigned;
	long long size;
	unsigned line;
} enumc_t;

typedef struct {
	enumc_t *v;
	size_t n, cap;
} evec_t;

static nvec_t g_structs, g_typedefs, g_macros;
static evec_t g_enumcs;

static char *cxdup(CXString s)
{
	char *d = xstrdup(clang_getCString(s));
	clang_disposeString(s);
	return d;
}

static void npush(nvec_t *v, CXCursor c)
{
	named_t e = { .name = cxdup(clang_getCursorSpelling(c)), .cur = c };
	vec_push(&v->v, &v->n, &v->cap, sizeof e, &e);
}

static const named_t *nfind(const nvec_t *v, const char *name)
{
	for (size_t i = 0; i < v->n; i++)
		if (strcmp(v->v[i].name, name) == 0)
			return &v->v[i];
	return nullptr;
}

static bool type_is_unsigned(CXType t)
{
	switch (clang_getCanonicalType(t).kind) {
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

static enum CXChildVisitResult enumc_cb(CXCursor c, CXCursor parent, CXClientData d)
{
	if (clang_getCursorKind(c) != CXCursor_EnumConstantDecl)
		return CXChildVisit_Continue;
	CXType it = clang_getEnumDeclIntegerType(parent);
	enumc_t e = {
		.name = cxdup(clang_getCursorSpelling(c)),
		.enum_name = cxdup(clang_getCursorSpelling(parent)),
		.sval = clang_getEnumConstantDeclValue(c),
		.uval = clang_getEnumConstantDeclUnsignedValue(c),
		.is_unsigned = type_is_unsigned(it),
		.size = clang_Type_getSizeOf(it),
	};
	clang_getSpellingLocation(clang_getCursorLocation(c), nullptr, &e.line, nullptr, nullptr);
	vec_push(&((evec_t *)d)->v, &((evec_t *)d)->n, &((evec_t *)d)->cap, sizeof e, &e);
	return CXChildVisit_Continue;
}

static enum CXChildVisitResult top_cb(CXCursor c, CXCursor parent, CXClientData d)
{
	(void)parent;
	(void)d;
	switch (clang_getCursorKind(c)) {
	case CXCursor_StructDecl:
	case CXCursor_UnionDecl:
		if (clang_isCursorDefinition(c) && !clang_Cursor_isAnonymous(c))
			npush(&g_structs, c);
		break;
	case CXCursor_TypedefDecl:
		npush(&g_typedefs, c);
		break;
	case CXCursor_EnumDecl:
		clang_visitChildren(c, enumc_cb, &g_enumcs);
		break;
	case CXCursor_MacroDefinition:
		npush(&g_macros, c);
		break;
	default:
		break;
	}
	return CXChildVisit_Continue;
}

static const enumc_t *efind(const char *name)
{
	for (size_t i = 0; i < g_enumcs.n; i++)
		if (strcmp(g_enumcs.v[i].name, name) == 0)
			return &g_enumcs.v[i];
	return nullptr;
}

/* El cuerpo de una macro, para la documentación del IR: los tokens después del nombre. */
static char *macro_body(CXCursor c)
{
	CXTranslationUnit tu = clang_Cursor_getTranslationUnit(c);
	CXToken *toks;
	unsigned n;
	clang_tokenize(tu, clang_getCursorExtent(c), &toks, &n);
	size_t cap = 64;
	char *out = xrealloc(nullptr, cap);
	out[0] = '\0';
	for (unsigned i = 1; i < n; i++) {
		char *s = cxdup(clang_getTokenSpelling(tu, toks[i]));
		while (strlen(out) + strlen(s) + 2 > cap)
			out = xrealloc(out, cap *= 2);
		if (i > 1)
			strcat(out, " ");
		strcat(out, s);
		free(s);
	}
	clang_disposeTokens(tu, toks, n);
	return out;
}

typedef struct {
	char *name;
	char *c;
	bool is_unsigned;
	long long size, sval;
	unsigned long long uval;
	unsigned line;
} macroc_t;

static void check_diagnostics(CXTranslationUnit tu, const char *what)
{
	unsigned nerr = 0;
	for (unsigned i = 0, n = clang_getNumDiagnostics(tu); i < n; i++) {
		CXDiagnostic dg = clang_getDiagnostic(tu, i);
		if (clang_getDiagnosticSeverity(dg) >= CXDiagnostic_Error) {
			CXString msg = clang_formatDiagnostic(dg, clang_defaultDiagnosticDisplayOptions());
			fprintf(stderr, "%s\n", clang_getCString(msg));
			clang_disposeString(msg);
			nerr++;
		}
		clang_disposeDiagnostic(dg);
	}
	if (nerr)
		dief("%s tiene errores de compilación", what);
}

/* Evalúa las macros enteras pedidas: un TU sintético incluye el header y declara, por macro,
 * `static const __typeof__(M) vkc_i = (M);`. clang evalúa el inicializador (sin ningún
 * evaluador nuestro) y el tipo da tamaño y signo. */
typedef struct {
	macroc_t *out;
	size_t n;
} evalctx_t;

static enum CXChildVisitResult eval_cb(CXCursor c, CXCursor parent, CXClientData d)
{
	(void)parent;
	evalctx_t *ctx = d;
	if (clang_getCursorKind(c) != CXCursor_VarDecl)
		return CXChildVisit_Continue;
	char *nm = cxdup(clang_getCursorSpelling(c));
	size_t idx;
	if (sscanf(nm, "vkc_%zu", &idx) == 1 && idx < ctx->n) {
		CXEvalResult r = clang_Cursor_Evaluate(c);
		if (!r || clang_EvalResult_getKind(r) != CXEval_Int)
			dief("la macro `%s` no es una constante entera para clang", ctx->out[idx].name);
		CXType t = clang_getCursorType(c);
		ctx->out[idx].is_unsigned = type_is_unsigned(t);
		ctx->out[idx].size = clang_Type_getSizeOf(t);
		if (ctx->out[idx].is_unsigned)
			ctx->out[idx].uval = clang_EvalResult_getAsUnsigned(r);
		else
			ctx->out[idx].sval = clang_EvalResult_getAsLongLong(r);
		clang_getSpellingLocation(clang_getCursorLocation(c), nullptr, &ctx->out[idx].line, nullptr, nullptr);
		clang_EvalResult_dispose(r);
	}
	free(nm);
	return CXChildVisit_Continue;
}

/* ── tipos de funciones ─────────────────────────────────────────────────────────── */

static const char *g_root;

typedef struct {
	char *names[32];
	int n;
} parmnames_t;

static enum CXChildVisitResult parm_cb(CXCursor c, CXCursor parent, CXClientData d)
{
	(void)parent;
	parmnames_t *p = d;
	if (clang_getCursorKind(c) == CXCursor_ParmDecl && p->n < 32)
		p->names[p->n++] = cxdup(clang_getCursorSpelling(c));
	return CXChildVisit_Continue;
}

static void emit_ftype(json_t *j, const char *key, CXType t);

/* names: nombres de los parámetros o nullptr; si no coinciden en cantidad con los tipos, es una falla. */
static void emit_proto(json_t *j, const char *key, CXType fn, const parmnames_t *names)
{
	json_obj_begin(j, key);
	emit_ftype(j, "ret", clang_getResultType(fn));
	int n = clang_getNumArgTypes(fn);
	if (names && names->n != n)
		dief("el prototipo tiene %d tipos de parámetro y %d nombres (¿cambió el header?)", n, names->n);
	json_arr_begin(j, "params");
	for (int i = 0; i < n; i++) {
		json_obj_begin(j, nullptr);
		if (names)
			json_str(j, "name", names->names[i]);
		emit_ftype(j, "type", clang_getArgType(fn, (unsigned)i));
		json_obj_end(j);
	}
	json_arr_end(j);
	json_obj_end(j);
}

/* Como tdesc_emit, pero un puntero a función lleva su prototipo (el IR del kernel lo deja opaco). */
static void emit_ftype(json_t *j, const char *key, CXType t)
{
	CXType canon = clang_getCanonicalType(t);
	if (canon.kind == CXType_Pointer) {
		CXType pt = clang_getPointeeType(canon);
		if (pt.kind == CXType_FunctionProto) {
			json_obj_begin(j, key);
			json_str(j, "kind", "funcptr");
			CXString s = clang_getTypeSpelling(t);
			json_str(j, "c", clang_getCString(s));
			clang_disposeString(s);
			emit_proto(j, "proto", pt, nullptr);
			json_obj_end(j);
			return;
		}
	}
	tdesc_emit(j, key, tdesc_from(t, g_root));
}

/* ── pedidos del manifiesto ─────────────────────────────────────────────────────── */

typedef enum { L_NONE, L_GLOBAL, L_INSTANCE, L_DEVICE } level_t;

static const char *level_name(level_t l)
{
	return l == L_GLOBAL ? "global" : l == L_INSTANCE ? "instance" : l == L_DEVICE ? "device" : "none";
}

static bool in_list(const char *s, const char *const *list)
{
	for (; *list; list++)
		if (strcmp(s, *list) == 0)
			return true;
	return false;
}

/* El nivel declarado en el manifiesto tiene que coincidir con la regla del registro de Vulkan: la
 * dispatchable del primer parámetro (el tipo canónico: `VkDevice` es `struct VkDevice_T *`). vkGetDeviceProcAddr es la excepción (VkDevice, se carga por
 * instancia). */
static void check_level(const char *fn, level_t lv, CXType proto)
{
	static const char *const inst_h[] = { "struct VkInstance_T *", "struct VkPhysicalDevice_T *", nullptr };
	static const char *const dev_h[] = { "struct VkDevice_T *", "struct VkQueue_T *", "struct VkCommandBuffer_T *",
		                             nullptr };
	char *first = nullptr;
	if (clang_getNumArgTypes(proto) > 0)
		first = cxdup(clang_getTypeSpelling(clang_getArgType(proto, 0)));
	const char *f = first ? first : "";
	bool ok;
	if (strcmp(fn, "vkGetDeviceProcAddr") == 0)
		ok = lv == L_INSTANCE;
	else if (lv == L_GLOBAL)
		ok = !in_list(f, inst_h) && !in_list(f, dev_h);
	else if (lv == L_INSTANCE)
		ok = in_list(f, inst_h);
	else
		ok = in_list(f, dev_h);
	if (!ok)
		dief("`%s` está declarada de nivel %s pero su primer parámetro es `%s`", fn, level_name(lv), f);
	free(first);
}

typedef struct {
	char *fn; /* nombre de la función ("vkCreateImage") o nullptr para un PFN suelto */
	char *pfn;
	level_t level;
} pfnreq_t;

static const char *const ARGV_FIXED[] = { "-x", "c", "-std=c23" };

static void usage(void)
{
	fputs("uso: midland-vk-extract --root DIR --manifest ARCHIVO --manifest-sha256 HEX --out IR.json [--cflag "
	      "FLAG]...\n"
	      "  --root   directorio al que son relativas las rutas del manifiesto (la raíz del repo)\n"
	      "  --cflag  flag de clang para leer el header (los mismos que usa el programa C de referencia)\n",
	      stderr);
	exit(2);
}

int main(int argc, char **argv)
{
	const char *root = nullptr, *man_path = nullptr, *man_sha = nullptr, *out = nullptr;
	const char *cflags[64];
	int ncflags = 0;
	for (int i = 1; i < argc; i++) {
		if (i + 1 >= argc)
			usage();
		const char *k = argv[i], *v = argv[++i];
		if (strcmp(k, "--root") == 0)
			root = v;
		else if (strcmp(k, "--manifest") == 0)
			man_path = v;
		else if (strcmp(k, "--manifest-sha256") == 0)
			man_sha = v;
		else if (strcmp(k, "--out") == 0)
			out = v;
		else if (strcmp(k, "--cflag") == 0 && ncflags < 64)
			cflags[ncflags++] = v;
		else
			usage();
	}
	if (!root || !man_path || !man_sha || !out)
		usage();
	char rootabs[PATH_MAX];
	if (!realpath(root, rootabs))
		die("%s", "--root no existe");
	g_root = rootabs;

	manifest_t man;
	manifest_load(&man, man_path);
	if (man.vk_header.n != 1)
		dief("el manifiesto tiene que tener exactamente un `vk_header` (tiene %zu)", man.vk_header.n);
	char header[PATH_MAX];
	snprintf(header, sizeof header, "%s/%s", rootabs, man.vk_header.v[0]);
	if (access(header, R_OK) != 0)
		dief("no se puede leer %s", header);

	const char *args[80];
	int nargs = 0;
	for (size_t i = 0; i < sizeof ARGV_FIXED / sizeof *ARGV_FIXED; i++)
		args[nargs++] = ARGV_FIXED[i];
	for (int i = 0; i < ncflags; i++)
		args[nargs++] = cflags[i];

	/* ── TU 1: el header, con el registro de preprocesador (para las macros) ── */
	CXIndex idx = clang_createIndex(0, 0);
	CXTranslationUnit tu;
	if (clang_parseTranslationUnit2(idx, header, args, nargs, nullptr, 0,
	                                CXTranslationUnit_DetailedPreprocessingRecord, &tu) != CXError_Success)
		dief("libclang no pudo parsear %s", header);
	check_diagnostics(tu, header);
	clang_visitChildren(clang_getTranslationUnitCursor(tu), top_cb, nullptr);
	fprintf(stderr, "==> %s: %zu structs/unions · %zu typedefs · %zu enumeradores · %zu macros\n",
	        man.vk_header.v[0], g_structs.n, g_typedefs.n, g_enumcs.n, g_macros.n);

	/* ── Funciones y PFN pedidos ── */
	pfnreq_t reqs[256];
	size_t nreq = 0;
	struct {
		const strvec_t *v;
		level_t lv;
		bool is_fn;
	} sets[] = {
		{ &man.vk_global_fn, L_GLOBAL, true },
		{ &man.vk_instance_fn, L_INSTANCE, true },
		{ &man.vk_device_fn, L_DEVICE, true },
		{ &man.vk_pfn, L_NONE, false },
	};
	for (size_t s = 0; s < sizeof sets / sizeof *sets; s++)
		for (size_t i = 0; i < sets[s].v->n; i++) {
			if (nreq == 256)
				die("%s", "demasiadas funciones");
			const char *nm = sets[s].v->v[i];
			char buf[256];
			if (sets[s].is_fn)
				snprintf(buf, sizeof buf, "PFN_%s", nm);
			else
				snprintf(buf, sizeof buf, "%s", nm);
			reqs[nreq++] = (pfnreq_t){ .fn = sets[s].is_fn ? xstrdup(nm) : nullptr,
				                   .pfn = xstrdup(buf),
				                   .level = sets[s].lv };
		}

	/* ── Structs raíz: se registran todos antes de emitir (los dependientes entran solos) ── */
	for (size_t i = 0; i < man.vk_struct.n; i++) {
		const named_t *s = nfind(&g_structs, man.vk_struct.v[i]);
		if (!s)
			dief("`vk_struct %s`: no hay ninguna struct/union con ese nombre en %s", man.vk_struct.v[i],
			     man.vk_header.v[0]);
		records_add_decl(s->cur, rootabs);
	}

	/* ── Macros pedidas: se evalúan con clang en un TU sintético ── */
	size_t nmac = 0;
	macroc_t macs[512];
	for (size_t i = 0; i < man.vk_const.n; i++) {
		const char *nm = man.vk_const.v[i];
		if (efind(nm))
			continue;
		const named_t *m = nfind(&g_macros, nm);
		if (!m)
			dief("`vk_const %s`: no es un enumerador ni una macro de %s", nm, man.vk_header.v[0]);
		if (nmac == 512)
			die("%s", "demasiadas macros");
		macs[nmac] = (macroc_t){ .name = xstrdup(nm), .c = macro_body(m->cur) };
		nmac++;
	}
	if (nmac) {
		size_t cap = 1024 + nmac * 160;
		char *src = xrealloc(nullptr, cap);
		int off = snprintf(src, cap, "#include \"%s\"\n", header);
		for (size_t i = 0; i < nmac; i++)
			off += snprintf(src + off, cap - (size_t)off, "static const __typeof__(%s) vkc_%zu = (%s);\n",
			                macs[i].name, i, macs[i].name);
		struct CXUnsavedFile uf = { .Filename = "midland-vk-consts.c",
			                    .Contents = src,
			                    .Length = (unsigned long)off };
		CXTranslationUnit tu2;
		if (clang_parseTranslationUnit2(idx, "midland-vk-consts.c", args, nargs, &uf, 1, CXTranslationUnit_None,
		                                &tu2) != CXError_Success)
			die("%s", "libclang no pudo parsear el TU de constantes");
		check_diagnostics(tu2, "el TU de constantes");
		evalctx_t ec = { .out = macs, .n = nmac };
		clang_visitChildren(clang_getTranslationUnitCursor(tu2), eval_cb, &ec);
		clang_disposeTranslationUnit(tu2);
		free(src);
	}

	/* ── Emisión ── */
	FILE *f = fopen(out, "w");
	if (!f)
		dief("no se puede escribir %s", out);
	json_t j;
	json_init(&j, f);
	json_obj_begin(&j, nullptr);
	json_str(&j, "schema", "midland-vk/1");
	json_str(&j, "header", man.vk_header.v[0]);
	json_obj_begin(&j, "manifest");
	json_str(&j, "path", man_path);
	json_str(&j, "sha256", man_sha);
	json_obj_end(&j);
	json_obj_begin(&j, "extractor");
	CXString v = clang_getClangVersion();
	json_str(&j, "libclang", clang_getCString(v));
	clang_disposeString(v);
	json_arr_begin(&j, "cflags");
	for (int i = 0; i < nargs; i++)
		json_str(&j, nullptr, args[i]);
	json_arr_end(&j);
	json_obj_end(&j);

	json_arr_begin(&j, "roots");
	for (size_t i = 0; i < man.vk_struct.n; i++)
		json_str(&j, nullptr, man.vk_struct.v[i]);
	json_arr_end(&j);

	/* Typedefs: ANTES de las funciones, porque tdesc_from puede registrar más records. */
	json_arr_begin(&j, "typedefs");
	for (size_t i = 0; i < man.vk_typedef.n; i++) {
		const named_t *t = nfind(&g_typedefs, man.vk_typedef.v[i]);
		if (!t)
			dief("`vk_typedef %s`: no hay ningún typedef con ese nombre", man.vk_typedef.v[i]);
		json_obj_begin(&j, nullptr);
		json_str(&j, "name", t->name);
		tdesc_emit(&j, "type", tdesc_from(clang_getTypedefDeclUnderlyingType(t->cur), rootabs));
		json_obj_end(&j);
	}
	json_arr_end(&j);

	json_arr_begin(&j, "pfns");
	for (size_t i = 0; i < nreq; i++) {
		const named_t *t = nfind(&g_typedefs, reqs[i].pfn);
		if (!t)
			dief("no hay ningún typedef `%s` en %s", reqs[i].pfn, man.vk_header.v[0]);
		CXType canon = clang_getCanonicalType(clang_getTypedefDeclUnderlyingType(t->cur));
		CXType proto = canon.kind == CXType_Pointer ? clang_getPointeeType(canon) : canon;
		if (proto.kind != CXType_FunctionProto)
			dief("`%s` no es un puntero a función", reqs[i].pfn);
		if (reqs[i].fn)
			check_level(reqs[i].fn, reqs[i].level, proto);
		parmnames_t pn = { .n = 0 };
		clang_visitChildren(t->cur, parm_cb, &pn);
		json_obj_begin(&j, nullptr);
		json_str(&j, "name", reqs[i].pfn);
		if (reqs[i].fn) {
			json_str(&j, "fn", reqs[i].fn);
			json_str(&j, "level", level_name(reqs[i].level));
		} else {
			json_null(&j, "fn");
			json_null(&j, "level");
		}
		emit_proto(&j, "proto", proto, reqs[i].fn ? &pn : nullptr);
		json_obj_end(&j);
	}
	json_arr_end(&j);

	/* Constantes: en el orden del manifiesto. */
	json_arr_begin(&j, "constants");
	size_t nconst = 0, mi = 0;
	for (size_t i = 0; i < man.vk_const.n; i++) {
		const char *nm = man.vk_const.v[i];
		const enumc_t *e = efind(nm);
		json_obj_begin(&j, nullptr);
		json_str(&j, "name", nm);
		if (e) {
			json_str(&j, "kind", "enumerator");
			json_str(&j, "enum", e->enum_name);
			json_bool(&j, "unsigned", e->is_unsigned);
			json_int(&j, "size", e->size);
			if (e->is_unsigned)
				json_uint(&j, "value", e->uval);
			else
				json_int(&j, "value", e->sval);
			json_int(&j, "line", e->line);
		} else {
			macroc_t *m = &macs[mi++];
			json_str(&j, "kind", "macro");
			json_null(&j, "enum");
			json_bool(&j, "unsigned", m->is_unsigned);
			json_int(&j, "size", m->size);
			if (m->is_unsigned)
				json_uint(&j, "value", m->uval);
			else
				json_int(&j, "value", m->sval);
			json_str(&j, "c", m->c);
		}
		json_obj_end(&j);
		nconst++;
	}
	json_arr_end(&j);

	records_emit(&j);
	json_obj_begin(&j, "coverage");
	json_int(&j, "roots", (long long)man.vk_struct.n);
	json_int(&j, "types", (long long)records_count());
	json_int(&j, "typedefs", (long long)man.vk_typedef.n);
	json_int(&j, "constants", (long long)nconst);
	json_int(&j, "pfns", (long long)nreq);
	json_obj_end(&j);
	json_obj_end(&j);
	if (!json_ok(&j))
		die("%s", json_error(&j));
	if (fclose(f) != 0)
		dief("error al cerrar %s", out);
	fprintf(stderr,
	        "==> %zu structs raíz (%zu tipos con layout en total) · %zu typedefs · %zu constantes · %zu PFN · IR: "
	        "%s\n",
	        man.vk_struct.n, records_count(), man.vk_typedef.n, nconst, nreq, out);
	clang_disposeTranslationUnit(tu);
	clang_disposeIndex(idx);
	manifest_free(&man);
	return 0;
}
