#include "sysfind.h"

#include <stdio.h>
#include <string.h>

#include "types.h"
#include "util.h"

typedef struct {
	const analysis_t *an;
	const char *root;
	const char *src;
	syscall_t *sys;
	size_t nsys;
	int found;
	char *err;
	size_t errn;
} sysctx_t;

static syscall_t *sys_find(const sysctx_t *ctx, const char *name)
{
	for (size_t i = 0; i < ctx->nsys; i++)
		if (ctx->sys[i].wanted && strcmp(ctx->sys[i].name, name) == 0)
			return &ctx->sys[i];
	return nullptr;
}

static enum CXChildVisitResult find_syscalls(CXCursor c, CXCursor parent, CXClientData d)
{
	(void)parent;
	sysctx_t *ctx = d;
	if (clang_getCursorKind(c) != CXCursor_FunctionDecl || !clang_isCursorDefinition(c))
		return CXChildVisit_Continue;
	CXString sp = clang_getCursorSpelling(c);
	const char *fn = clang_getCString(sp);
	syscall_t *s = strncmp(fn, "__do_sys_", 9) == 0 ? sys_find(ctx, fn + 9) : nullptr;
	const summary_t *sum = s ? analysis_summary(ctx->an, fn) : nullptr;
	clang_disposeString(sp);
	if (!s || s->found)
		return CXChildVisit_Continue;
	if (!sum) {
		(void)snprintf(ctx->err, ctx->errn, "%s: hay __do_sys_ sin resumen del análisis", s->name);
		ctx->found = -1;
		return CXChildVisit_Break;
	}
	int n = clang_Cursor_getNumArguments(c);
	if (n > SYS_MAX_PARAMS) {
		(void)snprintf(ctx->err, ctx->errn, "%s: más de 6 parámetros", s->name);
		ctx->found = -1;
		return CXChildVisit_Break;
	}

	s->found = true;
	s->src = xstrdup(ctx->src);
	clang_getExpansionLocation(clang_getCursorLocation(c), nullptr, &s->line, nullptr, nullptr);

	/* SYSCALL_DEFINE0 en x86 se expande a __do_sys_X(const struct pt_regs *__unused). */
	if (n == 1) {
		CXString pn = clang_getCursorSpelling(clang_Cursor_getArgument(c, 0));
		if (strcmp(clang_getCString(pn), "__unused") == 0)
			n = 0;
		clang_disposeString(pn);
	}
	s->nparams = n;
	for (int i = 0; i < n; i++) {
		CXCursor a = clang_Cursor_getArgument(c, (unsigned)i);
		CXString pn = clang_getCursorSpelling(a);
		s->pname[i] = xstrdup(clang_getCString(pn));
		clang_disposeString(pn);
		s->ptype[i] = tdesc_from(clang_getCursorType(a), ctx->root);
		s->pflags[i] = sum->flags[i];
		s->pevidence[i] = sum->evidence[i] ? xstrdup(sum->evidence[i]) : nullptr;
	}
	s->creates_fd = sum->creates_fd;
	s->creates_evidence = sum->creates_evidence ? xstrdup(sum->creates_evidence) : nullptr;
	s->ret_fd = sum->ret_fd;
	s->ret_other = sum->ret_other;
	ctx->found++;
	return CXChildVisit_Continue;
}

int sysfind_tu(CXTranslationUnit tu, const analysis_t *an, const char *root, const char *src, syscall_t *sys,
               size_t nsys, char *err, size_t n)
{
	sysctx_t ctx = { .an = an, .root = root, .src = src, .sys = sys, .nsys = nsys, .err = err, .errn = n };
	clang_visitChildren(clang_getTranslationUnitCursor(tu), find_syscalls, &ctx);
	return ctx.found;
}
