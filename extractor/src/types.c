#include "types.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

[[noreturn]] static void oom(void)
{
	(void)fprintf(stderr, "FALLA: sin memoria\n");
	exit(1);
}

static char *dupstr(const char *s)
{
	char *d = strdup(s ? s : "");
	if (!d)
		oom();
	return d;
}

static char *cxdup(CXString s)
{
	char *d = dupstr(clang_getCString(s));
	clang_disposeString(s);
	return d;
}

/* Saca capas de azúcar (typedef, elaborated, atributos) sin perder el tag __user,
 * que vive en un BTFTagAttributed dentro de esas capas. */
static CXType peel(CXType t, bool *user)
{
	for (int guard = 0; guard < 64; guard++) {
		switch (t.kind) {
		case CXType_BTFTagAttributed: {
			CXString s = clang_getTypeSpelling(t);
			if (strstr(clang_getCString(s), "btf_type_tag(\"user\")"))
				*user = true;
			clang_disposeString(s);
			t = clang_Type_getModifiedType(t);
			break;
		}
		case CXType_Attributed:
			t = clang_Type_getModifiedType(t);
			break;
		case CXType_Elaborated:
			t = clang_Type_getNamedType(t);
			break;
		case CXType_Typedef:
			t = clang_getTypedefDeclUnderlyingType(clang_getTypeDeclaration(t));
			break;
		default:
			return t;
		}
	}
	return t;
}

/* `typedef struct X {...} __user *X_t;` — libclang pierde el tag dentro del typedef (el
 * subyacente sale como `struct X *`, medido con clang 22). Queda en el texto fuente: se
 * piden los TOKENS de la declaración a Clang (antes de expandir macros) y se busca
 * `__user` fuera de las llaves del cuerpo. Ancla: el identificador __user (desde 2004). */
static bool typedef_user(CXType t)
{
	for (int guard = 0; guard < 16; guard++) {
		if (t.kind == CXType_Elaborated) {
			t = clang_Type_getNamedType(t);
			continue;
		}
		if (t.kind != CXType_Typedef)
			return false;
		CXCursor decl = clang_getTypeDeclaration(t);
		CXType under = clang_getTypedefDeclUnderlyingType(decl);
		if (clang_getCanonicalType(under).kind == CXType_Pointer) {
			CXTranslationUnit tu = clang_Cursor_getTranslationUnit(decl);
			CXToken *toks;
			unsigned n;
			clang_tokenize(tu, clang_getCursorExtent(decl), &toks, &n);
			int depth = 0;
			bool hit = false;
			for (unsigned i = 0; i < n && !hit; i++) {
				CXString s = clang_getTokenSpelling(tu, toks[i]);
				const char *sp = clang_getCString(s);
				if (strcmp(sp, "{") == 0)
					depth++;
				else if (strcmp(sp, "}") == 0)
					depth--;
				else if (depth == 0 && strcmp(sp, "__user") == 0)
					hit = true;
				clang_disposeString(s);
			}
			clang_disposeTokens(tu, toks, n);
			if (hit)
				return true;
		}
		t = under; /* typedef de typedef */
	}
	return false;
}

static const char *rel(const char *path, const char *root)
{
	size_t n = strlen(root);
	if (n && strncmp(path, root, n) == 0)
		return path[n] == '/' ? path + n + 1 : path + n;
	return path;
}

typedef struct {
	const char *root;
	CXType parent;
	size_t idx;
	const char *parent_tag;
} fieldctx_t;

static enum CXVisitorResult count_field(CXCursor c, CXClientData data)
{
	(void)c;
	(*(size_t *)data)++;
	return CXVisit_Continue;
}

static void record_register(CXType canon, const char *root);

static enum CXVisitorResult fill_field(CXCursor c, CXClientData data)
{
	fieldctx_t *ctx = data;
	record_t *r = records_at(ctx->idx);
	field_t *f = &r->fields[r->nfields++];
	/* Un miembro anónimo (`union { ... };` dentro de una struct) no tiene nombre, pero
	 * libclang lo deletrea como "union X::(anonymous at ...)". En el IR va "". */
	CXCursor fdecl = clang_getTypeDeclaration(clang_getCanonicalType(clang_getCursorType(c)));
	bool anon_member = !clang_Cursor_isNull(fdecl) && clang_Cursor_isAnonymousRecordDecl(fdecl);
	f->name = anon_member ? cxdup(clang_getCursorDisplayName(clang_getNullCursor()))
	                      : cxdup(clang_getCursorSpelling(c));
	f->offset_bits = clang_Cursor_getOffsetOfField(c);
	f->bit_width = clang_Cursor_isBitField(c) ? clang_getFieldDeclBitWidth(c) : -1;
	f->type = tdesc_from(clang_getCursorType(c), ctx->root);
	/* tdesc_from puede haber registrado records nuevos y realocado el registro: `r` ya no vale. */
	return CXVisit_Continue;
}

static enum CXChildVisitResult find_packed(CXCursor c, CXCursor parent, CXClientData d)
{
	(void)parent;
	if (clang_getCursorKind(c) == CXCursor_PackedAttr) {
		*(bool *)d = true;
		return CXChildVisit_Break;
	}
	return CXChildVisit_Continue;
}

/* Identidad de un record. El USR solo no alcanza: libclang da el MISMO USR a uniones
 * anónimas hermanas (medido en bpf_attr), y deduplicar por USR las fusionaba. Para los
 * anónimos se agrega la ubicación exacta de la definición. */
static char *record_key(CXCursor decl)
{
	char *usr = cxdup(clang_getCursorUSR(decl));
	if (!(clang_Cursor_isAnonymousRecordDecl(decl) || clang_Cursor_isAnonymous(decl)))
		return usr;
	CXCursor def = clang_getCursorDefinition(decl);
	if (clang_Cursor_isNull(def))
		def = decl;
	CXFile file;
	unsigned line, col;
	clang_getSpellingLocation(clang_getCursorLocation(def), &file, &line, &col, nullptr);
	char *fname = cxdup(clang_getFileName(file));
	size_t n = strlen(usr) + strlen(fname) + 32;
	char *key = malloc(n);
	if (!key)
		oom();
	(void)snprintf(key, n, "%s@%s:%u:%u", usr, fname, line, col);
	free(usr);
	free(fname);
	return key;
}

static void record_register(CXType canon, const char *root)
{
	CXCursor decl = clang_getTypeDeclaration(canon);
	char *usr = record_key(decl);
	if (records_find(usr)) {
		free(usr);
		return;
	}
	size_t idx = records_add(usr);
	record_t *r = records_at(idx);
	r->is_union = clang_getCursorKind(decl) == CXCursor_UnionDecl;
	r->anonymous = clang_Cursor_isAnonymousRecordDecl(decl) || clang_Cursor_isAnonymous(decl);
	if (r->anonymous) {
		char buf[64];
		(void)snprintf(buf, sizeof buf, "anon_%zu", idx);
		r->tag = dupstr(buf);
	} else {
		r->tag = cxdup(clang_getCursorSpelling(decl));
	}
	r->size = clang_Type_getSizeOf(canon);
	r->align = clang_Type_getAlignOf(canon);
	clang_visitChildren(clang_getCursorDefinition(decl), find_packed, &r->packed);

	/* La ubicación sale de la DEFINICIÓN: clang_getTypeDeclaration puede devolver una
	 * declaración adelantada (`struct statfs;` en include/linux/syscalls.h). */
	CXCursor def = clang_getCursorDefinition(decl);
	if (clang_Cursor_isNull(def))
		def = decl;
	CXFile file;
	unsigned line;
	clang_getSpellingLocation(clang_getCursorLocation(def), &file, &line, nullptr, nullptr);
	char *path = cxdup(clang_getFileName(file));
	r->header = dupstr(rel(path, root));
	r->uapi = strstr(path, "/uapi/") != nullptr;
	r->line = line;
	free(path);

	size_t n = 0;
	clang_Type_visitFields(canon, count_field, &n);
	r->fields = calloc(n ? n : 1, sizeof *r->fields);
	if (!r->fields)
		oom();
	fieldctx_t ctx = { .root = root, .parent = canon, .idx = idx };
	clang_Type_visitFields(canon, fill_field, &ctx);
}

void records_add_decl(CXCursor decl, const char *root)
{
	record_register(clang_getCanonicalType(clang_getCursorType(decl)), root);
}

tdesc_t *tdesc_from(CXType t, const char *root)
{
	bool user = false;
	CXType p = peel(t, &user);
	CXType canon = clang_getCanonicalType(p);
	tdesc_t *d;

	switch (canon.kind) {
	case CXType_Void:
		d = tdesc_new(T_VOID);
		break;
	case CXType_Pointer: {
		d = tdesc_new(T_PTR);
		d->size = clang_Type_getSizeOf(canon);
		/* Límite de libclang (medido con clang 22): clang_getPointeeType sobre el puntero
		 * con azúcar devuelve el apuntado SIN el tag __user y SIN const. Entonces:
		 *  - __user se lee del tipo del puntero completo, que el compilador imprime como
		 *    `T __attribute__((btf_type_tag("user")))*`. Vale para el nivel superior; en
		 *    punteros anidados el tag interno se pierde (documentado en docs/07).
		 *  - const se lee del apuntado del puntero CANÓNICO, que sí lo conserva. */
		CXString ps = clang_getTypeSpelling(p);
		d->user = strstr(clang_getCString(ps), "btf_type_tag(\"user\")") != nullptr || typedef_user(t);
		clang_disposeString(ps);
		CXType cpointee = clang_getPointeeType(canon);
		d->is_const = clang_isConstQualifiedType(cpointee);
		if (cpointee.kind == CXType_FunctionProto || cpointee.kind == CXType_FunctionNoProto)
			d->kind = T_FUNC;
		else
			d->sub = tdesc_from(cpointee, root);
		break;
	}
	case CXType_ConstantArray:
		d = tdesc_new(T_ARRAY);
		d->count = clang_getArraySize(canon);
		d->size = clang_Type_getSizeOf(canon);
		d->sub = tdesc_from(clang_getArrayElementType(p.kind == CXType_ConstantArray ? p : canon), root);
		break;
	case CXType_IncompleteArray:
		d = tdesc_new(T_ARRAY);
		d->count = -1;
		d->sub = tdesc_from(clang_getArrayElementType(canon), root);
		break;
	case CXType_Record:
		d = tdesc_new(T_RECORD);
		d->size = clang_Type_getSizeOf(canon);
		record_register(canon, root);
		d->record_usr = record_key(clang_getTypeDeclaration(canon));
		break;
	case CXType_Enum:
		d = tdesc_new(T_INT);
		d->size = clang_Type_getSizeOf(canon);
		d->is_signed = clang_getEnumDeclIntegerType(clang_getTypeDeclaration(canon)).kind >= CXType_Char_S &&
		               clang_getEnumDeclIntegerType(clang_getTypeDeclaration(canon)).kind <= CXType_Int128;
		break;
	case CXType_Bool:
	case CXType_Char_U:
	case CXType_UChar:
	case CXType_UShort:
	case CXType_UInt:
	case CXType_ULong:
	case CXType_ULongLong:
	case CXType_UInt128:
		d = tdesc_new(T_INT);
		d->size = clang_Type_getSizeOf(canon);
		break;
	case CXType_Char_S:
	case CXType_SChar:
	case CXType_Short:
	case CXType_Int:
	case CXType_Long:
	case CXType_LongLong:
	case CXType_Int128:
		d = tdesc_new(T_INT);
		d->size = clang_Type_getSizeOf(canon);
		d->is_signed = true;
		break;
	case CXType_Float:
	case CXType_Double:
	case CXType_LongDouble:
		d = tdesc_new(T_FLOAT);
		d->size = clang_Type_getSizeOf(canon);
		break;
	default:
		d = tdesc_new(T_OTHER);
		d->size = clang_Type_getSizeOf(canon);
	}
	d->c = cxdup(clang_getTypeSpelling(canon));
	return d;
}
