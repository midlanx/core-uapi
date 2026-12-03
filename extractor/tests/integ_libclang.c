/* Integración: los adaptadores de libclang (types.c, analysis.c, sysfind.c, macros.c) sobre C escrito acá,
 * que libclang parsea en memoria (unsaved files). Sólo lo que las unit tests no pueden cubrir: que de los
 * cursores salga lo que la parte pura espera. */
#include <clang-c/Index.h>
#include <stdlib.h>

#include "analysis.h"
#include "defs.h"
#include "macros.h"
#include "sysfind.h"
#include "tap.h"
#include "types.h"
#include "util.h"

#define FILE_NAME "/virtual/t.c"

static const char SRC[] =
	"#define __user __attribute__((btf_type_tag(\"user\")))\n"
	"#define _IOC_NONE 0U\n"
	"#define _IOC_WRITE 1U\n"
	"#define _IOC_READ 2U\n"
	"#define F(a, b) ((a) << (b))\n"
	"#define V(...) 1\n"
	"#define OBJ 1 + 2\n"
	"#define S_IOC _IOWR('s', 1, struct s)\n"
	"typedef unsigned short u16;\n"
	"typedef struct { int a; } anon_t;\n"
	"typedef struct inc inc_t;\n"
	"typedef double fp_t;\n"
	"typedef _Bool b_t;\n"
	"typedef struct s s_t;\n"
	"enum e { E1 = 1 };\n"
	"typedef enum e e_t;\n"
	"struct pt_regs;\n"
	"struct s {\n"
	"	char c;\n"
	"	int i;\n"
	"	unsigned bf : 3;\n"
	"	union { int u1; long u2; };\n"
	"	int flex[];\n"
	"};\n"
	"struct __attribute__((packed)) p { char a; int b; };\n"
	"typedef struct p __user *p_user_t;\n"
	"unsigned long copy_from_user(void *to, const void __user *from, unsigned long n);\n"
	"int get_unused_fd_flags(unsigned flags);\n"
	"void fd_install(unsigned fd, void *file);\n"
	"long PTR_ERR(const void *p);\n"
	"static long helper(const char __user *b, unsigned long n)\n"
	"{\n"
	"	char k[8];\n"
	"	return copy_from_user(k, b, n);\n"
	"}\n"
	"long __do_sys_foo(int fd, const char __user *buf, unsigned long n, struct s __user *sp, p_user_t pp)\n"
	"{\n"
	"	return helper(buf, n);\n"
	"}\n"
	"long __do_sys_mkfd(unsigned flags)\n"
	"{\n"
	"	int fd = get_unused_fd_flags(flags);\n"
	"	if (fd < 0)\n"
	"		return fd;\n"
	"	fd_install(fd, 0);\n"
	"	return fd;\n"
	"}\n"
	"long __do_sys_zero(const struct pt_regs *__unused)\n"
	"{\n"
	"	return 0;\n"
	"}\n"
	"long __do_sys_cast(unsigned long addr)\n"
	"{\n"
	"	return copy_from_user(0, (const void __user *)addr, 1) ? -14 : 0;\n"
	"}\n"
	"long __do_sys_err(void *p)\n"
	"{\n"
	"	long r;\n"
	"	r = PTR_ERR(p);\n"
	"	return r;\n"
	"}\n";

static CXTranslationUnit parse(CXIndex idx)
{
	struct CXUnsavedFile f = { FILE_NAME, SRC, sizeof SRC - 1 };
	const char *args[] = { "-x", "c", "-std=gnu11", "-nostdinc", "-DCMD=1" };
	CXTranslationUnit tu = nullptr;
	enum CXErrorCode e = clang_parseTranslationUnit2(idx, FILE_NAME, args, sizeof args / sizeof *args, &f, 1,
	                                                 CXTranslationUnit_DetailedPreprocessingRecord, &tu);
	if (e != CXError_Success)
		return nullptr;
	unsigned nerr = 0;
	for (unsigned i = 0; i < clang_getNumDiagnostics(tu); i++) {
		CXDiagnostic d = clang_getDiagnostic(tu, i);
		if (clang_getDiagnosticSeverity(d) >= CXDiagnostic_Error) {
			CXString s = clang_formatDiagnostic(d, clang_defaultDiagnosticDisplayOptions());
			diag("%s", clang_getCString(s));
			clang_disposeString(s);
			nerr++;
		}
		clang_disposeDiagnostic(d);
	}
	return nerr ? nullptr : tu;
}

/* ── CXType → descriptor ── */

/* Los descriptores viven hasta el final, como en el extractor (que los cuelga de su tabla de syscalls). */
static tdesc_t *g_keep[8];

typedef struct {
	const char *name;
	CXCursor found;
	enum CXCursorKind kind;
} find_t;

static enum CXChildVisitResult find_cb(CXCursor c, CXCursor parent, CXClientData d)
{
	(void)parent;
	find_t *f = d;
	CXString s = clang_getCursorSpelling(c);
	bool hit = clang_getCursorKind(c) == f->kind && clang_isCursorDefinition(c) &&
	           strcmp(clang_getCString(s), f->name) == 0;
	clang_disposeString(s);
	if (hit) {
		f->found = c;
		return CXChildVisit_Break;
	}
	return CXChildVisit_Continue;
}

static CXCursor find(CXTranslationUnit tu, enum CXCursorKind kind, const char *name)
{
	find_t f = { name, clang_getNullCursor(), kind };
	clang_visitChildren(clang_getTranslationUnitCursor(tu), find_cb, &f);
	return f.found;
}

static const record_t *record(const char *tag)
{
	for (size_t i = 0; i < records_count(); i++)
		if (strcmp(records_at(i)->tag, tag) == 0)
			return records_at(i);
	return nullptr;
}

static void tipos(CXTranslationUnit tu)
{
	diag("CXType → descriptor (types.c)");
	CXCursor s = find(tu, CXCursor_StructDecl, "s");
	CXCursor p = find(tu, CXCursor_StructDecl, "p");
	if (!ok(!clang_Cursor_isNull(s) && !clang_Cursor_isNull(p), "las structs están en el TU"))
		return;
	records_add_decl(s, "/virtual");
	records_add_decl(p, "/virtual");
	const record_t *r = record("s");
	if (!ok(r != nullptr, "struct s registrada") || !r)
		return;
	ok(r->size == 24 && r->align == 8 && !r->packed && !r->is_union && strcmp(r->header, "t.c") == 0 &&
	           r->line == 18,
	   "struct s: 24 bytes, alineada a 8, en t.c:18 (la ruta relativa a la raíz)");
	ok(r->nfields == 5, "cinco campos");
	if (r->nfields == 5) {
		ok(strcmp(r->fields[0].name, "c") == 0 && r->fields[0].offset_bits == 0 &&
		           r->fields[0].bit_width == -1 && r->fields[0].type->kind == T_INT &&
		           r->fields[0].type->size == 1 && r->fields[0].type->is_signed,
		   "c: char con signo en el bit 0");
		ok(r->fields[1].offset_bits == 32, "i en el bit 32");
		ok(strcmp(r->fields[2].name, "bf") == 0 && r->fields[2].offset_bits == 64 &&
		           r->fields[2].bit_width == 3 && !r->fields[2].type->is_signed,
		   "bf: bitfield de 3 bits sin signo en el bit 64");
		ok(r->fields[3].name[0] == '\0' && r->fields[3].offset_bits == 128 &&
		           r->fields[3].type->kind == T_RECORD,
		   "la union anónima: un miembro sin nombre en el bit 128");
		ok(r->fields[4].type->kind == T_ARRAY && r->fields[4].type->count == -1 &&
		           r->fields[4].offset_bits == 192,
		   "flex: arreglo flexible (count -1) en el bit 192");
		const record_t *u = nullptr;
		for (size_t i = 0; i < records_count(); i++)
			if (records_at(i)->anonymous)
				u = records_at(i);
		ok(u && u->is_union && u->size == 8 && strncmp(u->tag, "anon_", 5) == 0,
		   "la union anónima queda registrada con un tag sintetizado");
	}
	const record_t *rp = record("p");
	ok(rp && rp->packed && rp->size == 5 && rp->fields[1].offset_bits == 8,
	   "struct p: packed, 5 bytes, b en el bit 8");

	CXCursor fn = find(tu, CXCursor_FunctionDecl, "__do_sys_foo");
	tdesc_t *buf = g_keep[0] = tdesc_from(clang_getCursorType(clang_Cursor_getArgument(fn, 1)), "/virtual");
	ok(buf->kind == T_PTR && buf->user && buf->is_const && buf->size == 8 && buf->sub->kind == T_INT &&
	           buf->sub->size == 1,
	   "const char __user *: puntero __user (btf_type_tag(\"user\")) a const char");
	tdesc_t *fd = g_keep[1] = tdesc_from(clang_getCursorType(clang_Cursor_getArgument(fn, 0)), "/virtual");
	ok(fd->kind == T_INT && fd->is_signed && fd->size == 4 && strcmp(fd->c, "int") == 0, "int fd");
	tdesc_t *sp = g_keep[2] = tdesc_from(clang_getCursorType(clang_Cursor_getArgument(fn, 3)), "/virtual");
	ok(sp->kind == T_PTR && sp->user && !sp->is_const && sp->sub->kind == T_RECORD && sp->sub->size == 24,
	   "struct s __user *");
	tdesc_t *pp = g_keep[3] = tdesc_from(clang_getCursorType(clang_Cursor_getArgument(fn, 4)), "/virtual");
	ok(pp->kind == T_PTR && pp->user,
	   "un typedef de puntero __user conserva el __user (por los tokens del typedef)");
	tdesc_t *n = g_keep[4] = tdesc_from(clang_getCursorType(clang_Cursor_getArgument(fn, 2)), "/virtual");
	ok(n->kind == T_INT && !n->is_signed && n->size == 8, "unsigned long");
}

/* ── __do_sys_* y el análisis ── */

static void syscalls(CXTranslationUnit tu)
{
	diag("__do_sys_* y el análisis (analysis.c, sysfind.c)");
	analysis_t *an = analysis_run(tu);
	if (!ok(an != nullptr, "el análisis corre"))
		return;
	ok(analysis_functions(an) == 6, "seis funciones definidas");
	static syscall_t sys[6]; /* como g_sys del extractor: vive hasta el final */
	const char *names[] = { "foo", "mkfd", "zero", "cast", "err", "missing" };
	for (int i = 0; i < 6; i++)
		sys[i] = (syscall_t){ .name = xstrdup(names[i]), .nr = (unsigned)i, .wanted = true };
	char err[256];
	int found = sysfind_tu(tu, an, "/virtual", "t.c", sys, 6, err, sizeof err);
	is_i64(found, 5, "cinco syscalls encontradas en el TU");
	const syscall_t *foo = &sys[0];
	ok(foo->found && foo->nparams == 5 && strcmp(foo->pname[1], "buf") == 0 && strcmp(foo->src, "t.c") == 0 &&
	           foo->line == 36,
	   "foo: cinco parámetros, con nombre, archivo y línea");
	ok(foo->pflags[1] == PF_IN && foo->pevidence[1] && strcmp(foo->pevidence[1], "helper") == 0,
	   "foo: buf es IN a través de helper");
	ok(foo->pflags[0] == 0 && foo->pflags[2] == 0, "foo: fd y n no");
	is_str(direction(foo->pflags[1], foo->ptype[1]), "in", "foo: buf es in");
	is_str(direction(foo->pflags[3], foo->ptype[3]), "unknown", "foo: sp, sin evidencia, es unknown");
	ok(!foo->ret_fd && foo->ret_other && !foo->creates_fd, "foo devuelve otra cosa y no crea fds");
	const syscall_t *mk = &sys[1];
	ok(mk->creates_fd && strcmp(mk->creates_evidence, "get_unused_fd_flags") == 0, "mkfd crea un fd");
	ok(mk->ret_fd && !mk->ret_other, "mkfd devuelve un fd nuevo (el `return fd` bajo `if (fd < 0)` es error)");
	ok(sys[2].found && sys[2].nparams == 0,
	   "zero: SYSCALL_DEFINE0 (`const struct pt_regs *__unused`) no tiene parámetros");
	ok(!sys[2].ret_fd && sys[2].ret_other, "zero devuelve 0: otra cosa");
	/* La llamada se visita antes que el cast que está en su argumento: la evidencia es copy_from_user. */
	if (!ok(sys[3].pflags[0] == (PF_IN | PF_HIDDEN_PTR) && sys[3].pevidence[0] &&
	                strcmp(sys[3].pevidence[0], "copy_from_user") == 0,
	        "cast: un entero convertido en puntero __user y leído es IN y puntero oculto"))
		diag("  flags %#x evidencia %s", sys[3].pflags[0], sys[3].pevidence[0] ? sys[3].pevidence[0] : "-");
	ok(!sys[3].ret_fd && sys[3].ret_other, "cast: `?: -14 : 0` es error u otra cosa");
	ok(!sys[4].ret_fd && !sys[4].ret_other, "err: una variable asignada con PTR_ERR sólo devuelve errores");
	ok(!sys[5].found, "missing no está en el TU");
	ok(sysfind_tu(tu, an, "/virtual", "t.c", sys, 6, err, sizeof err) == 0, "lo que ya se encontró no se repite");
	analysis_free(an);
}

/* ── La tabla de macros y el resolvedor de tipos ── */

static char *joined(const cmacro_t *m)
{
	size_t len = 1;
	for (size_t i = 0; i < m->nbody; i++)
		len += strlen(m->body[i]) + 1;
	char *s = calloc(1, len);
	for (size_t i = 0; i < m->nbody; i++) {
		if (i)
			strcat(s, " ");
		strcat(s, m->body[i]);
	}
	return s;
}

static void macros(CXTranslationUnit tu)
{
	diag("los tokens de las macros y el resolvedor de tipos (macros.c)");
	static manifest_t man = {};
	macros_init(&man, "/virtual");
	macros_tu_load(tu, "t.c");
	const cmacros_t *mt = macros_tu_macros();
	const ctypes_t *ty = macros_tu_types();
	const cmacro_t *f = mt->find(mt->ctx, "F");
	if (ok(f && f->avail && f->funclike && f->nparams == 2, "F: con dos parámetros") && f) {
		ok(strcmp(f->params[0], "a") == 0 && strcmp(f->params[1], "b") == 0, "los parámetros a y b");
		char *s = joined(f);
		is_str(s, "( ( a ) << ( b ) )", "el cuerpo, token por token");
		free(s);
	}
	const cmacro_t *v = mt->find(mt->ctx, "V");
	ok(v && v->avail && v->variadic, "V es variádica");
	const cmacro_t *o = mt->find(mt->ctx, "OBJ");
	ok(o && !o->funclike && o->nbody == 3, "OBJ: una macro objeto de tres tokens");
	const cmacro_t *cmd = mt->find(mt->ctx, "CMD");
	if (!ok(cmd && cmd->avail && cmd->nbody == 1 && strcmp(cmd->body[0], "1") == 0,
	        "una macro de la línea de comandos (-DCMD=1) también se lee"))
		diag("  cmd=%p avail=%d nbody=%zu b0=%s", (void *)cmd, cmd ? cmd->avail : -1, cmd ? cmd->nbody : 0,
		     cmd && cmd->nbody ? cmd->body[0] : "-");
	ok(mt->find(mt->ctx, "NO_EXISTE") == nullptr, "un nombre que no es macro");

	cty_t t;
	ok(ty->has_typedef(ty->ctx, "u16") && !ty->has_typedef(ty->ctx, "s"), "has_typedef");
	ok(ty->typedef_type(ty->ctx, "u16", &t) == CTY_OK && t.size == 2 && t.uns && t.intlike && !t.is_rec,
	   "u16: 2 bytes sin signo");
	/* clang deletrea una struct sin tag con el nombre de su typedef: es el mismo nombre que le da el registro de
	 * tipos (types.c), así que el ioctl y el tipo quedan enlazados. */
	ok(ty->typedef_type(ty->ctx, "anon_t", &t) == CTY_OK && t.size == 4 && t.is_rec && t.record &&
	           strcmp(t.record, "anon_t") == 0,
	   "un typedef de una struct sin tag toma el nombre del typedef");
	ok(ty->typedef_type(ty->ctx, "s_t", &t) == CTY_OK && t.size == 24 && t.record && strcmp(t.record, "s") == 0,
	   "un typedef de struct s tiene su tag");
	ok(ty->typedef_type(ty->ctx, "inc_t", &t) == CTY_NO_SIZE,
	   "un typedef de una struct incompleta no tiene tamaño");
	ok(ty->typedef_type(ty->ctx, "fp_t", &t) == CTY_UNSUPPORTED, "double no es un tipo del evaluador");
	ok(ty->typedef_type(ty->ctx, "b_t", &t) == CTY_OK && t.is_bool && t.size == 1, "un typedef de _Bool");
	ok(ty->typedef_type(ty->ctx, "e_t", &t) == CTY_OK && t.size == 4 && t.intlike, "un typedef de enum es entero");
	ok(ty->typedef_type(ty->ctx, "nope", &t) == CTY_UNKNOWN, "un typedef que no está");
	ok(ty->tag_type(ty->ctx, "s", &t) == CTY_OK && t.size == 24 && t.is_rec && strcmp(t.record, "s") == 0,
	   "el tag s: 24 bytes");
	ok(ty->tag_type(ty->ctx, "inc", &t) == CTY_UNKNOWN, "un tag sin definición no está");

	char err[1024];
	cexpr_t c;
	cexpr_init(&c, mt, ty, nullptr, 0);
	{
		static char *const E[] = { (char *)"sizeof", (char *)"(", (char *)"u16", (char *)")",
			                   (char *)"+",      (char *)"F", (char *)"(",   (char *)"OBJ",
			                   (char *)",",      (char *)"1", (char *)")" };
		if (setjmp(c.jb)) {
			ok(false, "sizeof(u16) + F(OBJ, 1) se evalúa: %s", c.err);
		} else {
			expr_t *e = cexpr_eval(&c, E, sizeof E / sizeof *E);
			/* F(OBJ, 1) → ((1 + 2) << (1)) = 6; más sizeof(u16) = 8, unsigned long */
			ok(e->k == E_INT && e->bits == 8 && e->uns && e->size == 8,
			   "sizeof(u16) + F(OBJ, 1) = 8 con las macros y los tipos del TU");
		}
	}
	cexpr_free(&c);

	static const char *const HDR[] = { "t.h" };
	defs_t *d = defs_new(HDR);
	ok(defs_macro(d, mt->find(mt->ctx, "S_IOC"), 0, 8, "t.c", mt, ty, err, sizeof err) && defs_n_ioctls(d) == 1,
	   "S_IOC es un ioctl");
	char *buf = nullptr;
	size_t len = 0;
	FILE *fp = open_memstream(&buf, &len);
	json_t j;
	json_init(&j, fp);
	json_obj_begin(&j, nullptr);
	defs_emit_ioctls(d, &j);
	json_obj_end(&j);
	(void)fclose(fp);
	ok(strstr(buf, "\"c\": \"_IOWR ( 's' , 1 , struct s )\"") &&
	           strstr(buf, "\"arg\": {\n        \"c\": \"struct s\",\n        \"record\": \"s\",\n        "
	                       "\"size\": 24\n"),
	   "_IOWR('s', 1, struct s): el tamaño de la struct lo da clang");
	free(buf);
	defs_free(d);
	macros_tu_free();
}

int main(void)
{
	CXIndex idx = clang_createIndex(0, 0);
	CXTranslationUnit tu = parse(idx);
	if (!ok(tu != nullptr, "libclang parsea el C de la prueba, en memoria y sin errores"))
		return tap_done();
	tipos(tu);
	syscalls(tu);
	macros(tu);
	clang_disposeTranslationUnit(tu);
	clang_disposeIndex(idx);
	return tap_done();
}
