/* midland-uapi-extract — PoC del extractor de UAPI (C23 + libclang).
 *
 * Lee el kernel con su propio tooling y emite UAPI.json: la información, no la
 * implementación. Fuentes:
 *   - scripts/syscalltbl.sh        → número, nombre, noreturn
 *   - compile_commands.json        → flags exactos de Kbuild (scripts/clang-tools/)
 *   - libclang sobre cada .c       → firmas, __user, layouts, semántica de recursos
 *
 * Regla: si un ancla falta, falla con mensaje; nunca emite menos en silencio.
 */
#include <clang-c/CXCompilationDatabase.h>
#include <clang-c/Index.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "analysis.h"
#include <fnmatch.h>

#include "json.h"
#include "macros.h"
#include "manifest.h"
#include "syscall.h"
#include "sysfind.h"
#include "types.h"
#include "util.h"

#define MAX_SRCS 512
static syscall_t g_sys[SYS_MAX];
static size_t g_nsys;

/* Fuentes que no aportaron nada, con el motivo. Se reportan en el IR: no se esconden. */
typedef struct {
	char *src;
	const char *why;
} skipped_t;
static skipped_t g_skipped[MAX_SRCS];
static size_t g_nskipped;

static void skip_src(const char *src, const char *why)
{
	g_skipped[g_nskipped++] = (skipped_t){ .src = xstrdup(src), .why = why };
	(void)fprintf(stderr, "    %-34s omitido: %s\n", src, why);
}

static char *dupstr(const char *s)
{
	return xstrdup(s);
}

/* Salida de scripts/syscalltbl.sh: __SYSCALL(nr, sys_x) / __SYSCALL_NORETURN(nr, sys_x). */
static void read_tbl(const char *path)
{
	FILE *f = fopen(path, "r");
	if (!f)
		die("no se puede abrir la tabla %s", path);
	char err[1024];
	bool ok = tbl_read(f, path, g_sys, SYS_MAX, &g_nsys, err, sizeof err);
	(void)fclose(f);
	if (!ok)
		dief("%s", err);
}

static const manifest_t *g_man; /* nullptr sin --manifest */
static const char *g_man_path, *g_man_sha;

/* is_src: aporta syscalls (se analiza) · si no, es un `tu`: sólo se leen sus headers. */
static void process(CXCompilationDatabase db, const char *root, const char *kbuild, const char *src, bool is_src)
{
	char abs[PATH_MAX];
	if (snprintf(abs, sizeof abs, "%s/%s", root, src) >= (int)sizeof abs)
		die("ruta demasiado larga: %s", src);

	/* Ancla: el .<obj>.o.cmd que deja Kbuild es la prueba de que el archivo se compiló con
	 * esta configuración. Sin él NO se consulta la base: libclang "interpola" flags de
	 * archivos vecinos para fuentes que no están (medido con mm/nommu.c), y eso es
	 * extraer con flags inventados. */
	const char *slash = strrchr(src, '/');
	const char *base = slash ? slash + 1 : src;
	int dirlen = slash ? (int)(slash - src) : 0;
	char cmdfile[PATH_MAX];
	if (snprintf(cmdfile, sizeof cmdfile, "%s/%.*s%s.%.*s.o.cmd", kbuild, dirlen, src, slash ? "/" : "",
	             (int)(strlen(base) - 2), base) >= (int)sizeof cmdfile)
		die("ruta demasiado larga: %s", src);
	if (access(cmdfile, R_OK) != 0) {
		if (!is_src)
			dief("el `tu` %s no se compiló con esta configuración (no hay .o.cmd)", src);
		skip_src(src, "Kbuild no lo compiló con esta configuración (no hay .o.cmd)");
		return;
	}
	CXCompileCommands cmds = clang_CompilationDatabase_getCompileCommands(db, abs);
	if (clang_CompileCommands_getSize(cmds) == 0) {
		clang_CompileCommands_dispose(cmds);
		if (!is_src)
			dief("el `tu` %s no tiene entrada en compile_commands.json", src);
		skip_src(src, "no se compila con esta configuración del kernel (sin entrada en compile_commands.json)");
		return;
	}
	CXCompileCommand cmd = clang_CompileCommands_getCommand(cmds, 0);

	unsigned n = clang_CompileCommand_getNumArgs(cmd);
	const char **argv = calloc(n + 4, sizeof *argv);
	CXString *keep = calloc(n, sizeof *keep);
	if (!argv || !keep)
		die("%s", "sin memoria");
	int argc = 0;
	bool skip_next = false;
	for (unsigned i = 0; i < n; i++) {
		keep[i] = clang_CompileCommand_getArg(cmd, i);
		const char *a = clang_getCString(keep[i]);
		if (skip_next) {
			skip_next = false;
			continue;
		}
		if (!skip_arg(a, &skip_next))
			argv[argc++] = a;
	}
	/* Forzar que __user se exprese como btf_type_tag("user") (compiler_types.h). */
	argv[argc++] = "-DCONFIG_DEBUG_INFO_BTF=1";
	argv[argc++] = "-DCONFIG_PAHOLE_HAS_BTF_TAG=1";

	CXString dir = clang_CompileCommand_getDirectory(cmd);
	if (chdir(clang_getCString(dir)) != 0)
		die("no se puede entrar a %s", clang_getCString(dir));
	clang_disposeString(dir);

	CXIndex idx = clang_createIndex(0, 0);
	CXTranslationUnit tu;
	enum CXErrorCode err = clang_parseTranslationUnit2FullArgv(
		idx, nullptr, argv, argc, nullptr, 0,
		g_man ? CXTranslationUnit_DetailedPreprocessingRecord : CXTranslationUnit_None, &tu);
	if (err != CXError_Success)
		die("libclang no pudo parsear %s", src);

	unsigned ndiag = clang_getNumDiagnostics(tu), nerr = 0;
	for (unsigned i = 0; i < ndiag; i++) {
		CXDiagnostic dg = clang_getDiagnostic(tu, i);
		if (clang_getDiagnosticSeverity(dg) >= CXDiagnostic_Error) {
			CXString msg = clang_formatDiagnostic(dg, clang_defaultDiagnosticDisplayOptions());
			(void)fprintf(stderr, "%s\n", clang_getCString(msg));
			clang_disposeString(msg);
			nerr++;
		}
		clang_disposeDiagnostic(dg);
	}
	if (nerr)
		die("%s tiene errores de compilación con los flags de Kbuild", src);

	if (is_src) {
		analysis_t *an = analysis_run(tu);
		if (!an)
			die("el análisis falló en %s", src);
		char err[512];
		int found = sysfind_tu(tu, an, root, src, g_sys, g_nsys, err, sizeof err);
		if (found < 0)
			dief("%s", err);
		if (found == 0)
			skip_src(src, "no define ninguna syscall pedida de la tabla x86_64 (o ya se extrajeron de otro "
			              "archivo)");
		else
			(void)fprintf(stderr, "    %-34s %3d syscalls · %5zu funciones · %d iter\n", src, found,
			              analysis_functions(an), analysis_iterations(an));
		analysis_free(an);
	} else {
		(void)fprintf(stderr, "    %-34s (tu: sólo headers)\n", src);
	}
	if (g_man)
		macros_scan_tu(tu, src);
	clang_disposeTranslationUnit(tu);
	clang_disposeIndex(idx);
	for (unsigned i = 0; i < n; i++)
		clang_disposeString(keep[i]);
	free(keep);
	free(argv);
	clang_CompileCommands_dispose(cmds);
}

static void emit(const char *out, const char *rev, const char *config, char **srcs, int nsrcs)
{
	size_t table = 0;
	for (size_t i = 0; i < g_nsys; i++)
		table += g_sys[i].wanted;
	FILE *f = fopen(out, "w");
	if (!f)
		die("no se puede escribir %s", out);
	qsort(g_sys, g_nsys, sizeof *g_sys, by_nr);
	size_t found = 0;
	for (size_t i = 0; i < g_nsys; i++)
		found += g_sys[i].found;
	if (g_man && found != table)
		for (size_t i = 0; i < g_nsys; i++)
			if (g_sys[i].wanted && !g_sys[i].found)
				dief("la syscall `%s` está pedida por el manifiesto y no aparece en ningún `src`",
				     g_sys[i].name);

	json_t j;
	json_init(&j, f);
	json_obj_begin(&j, nullptr);
	json_str(&j, "schema", "midland-uapi/1");
	json_obj_begin(&j, "kernel");
	json_str(&j, "rev", rev);
	json_str(&j, "arch", "x86_64");
	json_str(&j, "config", config);
	json_obj_end(&j);

	if (g_man) {
		json_obj_begin(&j, "manifest");
		json_str(&j, "path", g_man_path);
		json_str(&j, "sha256", g_man_sha);
		json_obj_end(&j);
	} else {
		json_null(&j, "manifest");
	}

	json_obj_begin(&j, "extractor");
	CXString v = clang_getClangVersion();
	json_str(&j, "libclang", clang_getCString(v));
	clang_disposeString(v);
	json_arr_begin(&j, "sources");
	for (int i = 0; i < nsrcs; i++)
		json_str(&j, nullptr, srcs[i]);
	json_arr_end(&j);
	json_arr_begin(&j, "tus");
	if (g_man)
		for (size_t i = 0; i < g_man->tu.n; i++)
			json_str(&j, nullptr, g_man->tu.v[i]);
	json_arr_end(&j);
	json_obj_end(&j);

	json_obj_begin(&j, "coverage");
	json_int(&j, "table", (long long)table);
	json_int(&j, "extracted", (long long)found);
	json_int(&j, "types", (long long)records_count());
	json_arr_begin(&j, "missing");
	for (size_t i = 0; i < g_nsys; i++)
		if (g_sys[i].wanted && !g_sys[i].found)
			json_str(&j, nullptr, g_sys[i].name);
	json_arr_end(&j);
	json_arr_begin(&j, "skipped_sources");
	for (size_t i = 0; i < g_nskipped; i++) {
		json_obj_begin(&j, nullptr);
		json_str(&j, "file", g_skipped[i].src);
		json_str(&j, "why", g_skipped[i].why);
		json_obj_end(&j);
	}
	json_arr_end(&j);
	json_int(&j, "constants", g_man ? (long long)macros_n_constants() : 0);
	json_int(&j, "ioctls", g_man ? (long long)macros_n_ioctls() : 0);
	if (g_man)
		macros_emit_skipped(&j);
	else {
		json_arr_begin(&j, "skipped_macros");
		json_arr_end(&j);
	}
	json_obj_end(&j);

	json_arr_begin(&j, "syscalls");
	for (size_t i = 0; i < g_nsys; i++) {
		syscall_t *s = &g_sys[i];
		if (!s->found)
			continue;
		json_obj_begin(&j, nullptr);
		json_str(&j, "name", s->name);
		json_int(&j, "nr", s->nr);
		json_bool(&j, "noreturn", s->noreturn);
		json_obj_begin(&j, "source");
		json_str(&j, "file", s->src);
		json_int(&j, "line", s->line);
		json_obj_end(&j);
		json_obj_begin(&j, "returns");
		json_str(&j, "c", "long");
		/* new_fd: TODO return es un fd nuevo o un error → el backend puede usar OwnedFd.
		 * may_return_fd: a veces fd, a veces otra cosa (bpf, seccomp) → no es OwnedFd.
		 * creates_fd: efecto (fork crea un pidfd y devuelve un pid; pipe2 devuelve 0). */
		json_bool(&j, "new_fd", s->ret_fd && !s->ret_other);
		json_bool(&j, "may_return_fd", s->ret_fd && s->ret_other);
		json_bool(&j, "creates_fd", s->creates_fd);
		if (s->creates_evidence)
			json_str(&j, "evidence", s->creates_evidence);
		json_obj_end(&j);
		json_arr_begin(&j, "params");
		for (int p = 0; p < s->nparams; p++) {
			json_obj_begin(&j, nullptr);
			json_str(&j, "name", s->pname[p]);
			tdesc_emit(&j, "type", s->ptype[p]);
			json_str(&j, "direction", direction(s->pflags[p], s->ptype[p]));
			emit_flags(&j, s->pflags[p]);
			if (s->pevidence[p])
				json_str(&j, "evidence", s->pevidence[p]);
			json_obj_end(&j);
		}
		json_arr_end(&j);
		json_obj_end(&j);
	}
	json_arr_end(&j);
	records_emit(&j);
	if (g_man) {
		macros_emit_constants(&j);
		macros_emit_ioctls(&j);
	} else {
		json_arr_begin(&j, "constants");
		json_arr_end(&j);
		json_arr_begin(&j, "ioctls");
		json_arr_end(&j);
	}
	json_obj_end(&j);
	if (!json_ok(&j))
		die("%s", json_error(&j));
	if (fclose(f) != 0)
		die("error al cerrar %s", out);
	(void)fprintf(
		stderr,
		"==> %zu/%zu syscalls extraídas · %zu tipos con layout · %zu constantes · %zu ioctls · %zu macros "
		"salteadas · IR: %s\n",
		found, table, records_count(), g_man ? macros_n_constants() : 0, g_man ? macros_n_ioctls() : 0,
		g_man ? macros_n_skipped() : 0, out);
}

static void usage(void)
{
	(void)fputs("uso: midland-uapi-extract --kernel DIR --kbuild DIR --tbl ARCHIVO --rev SHA --config NOMBRE\n"
	            "                            --out UAPI.json (--src a.c ... | --srcs-file LISTA |\n"
	            "                                             --manifest ARCHIVO --manifest-sha256 HEX)\n",
	            stderr);
	exit(2);
}

static void add_src(char **srcs, int *n, const char *s)
{
	if (*n == MAX_SRCS)
		die("%s", "demasiados archivos fuente");
	srcs[(*n)++] = dupstr(s);
}

static void read_srcs(const char *path, char **srcs, int *n)
{
	FILE *f = fopen(path, "r");
	if (!f)
		die("no se puede abrir %s", path);
	char line[PATH_MAX];
	while (fgets(line, sizeof line, f)) {
		line[strcspn(line, "\r\n")] = '\0';
		if (line[0] && line[0] != '#')
			add_src(srcs, n, line);
	}
	(void)fclose(f);
}

int main(int argc, char **argv)
{
	const char *kernel = nullptr, *kbuild = nullptr, *tbl = nullptr, *rev = nullptr, *out = nullptr;
	const char *config = "?";
	char *srcs[MAX_SRCS];
	int nsrcs = 0;
	const char *man_path = nullptr, *man_sha = nullptr;
	for (int i = 1; i < argc; i++) {
		if (i + 1 >= argc)
			usage();
		const char *k = argv[i], *v = argv[++i];
		if (strcmp(k, "--kernel") == 0)
			kernel = v;
		else if (strcmp(k, "--kbuild") == 0)
			kbuild = v;
		else if (strcmp(k, "--tbl") == 0)
			tbl = v;
		else if (strcmp(k, "--rev") == 0)
			rev = v;
		else if (strcmp(k, "--config") == 0)
			config = v;
		else if (strcmp(k, "--out") == 0)
			out = v;
		else if (strcmp(k, "--manifest") == 0)
			man_path = v;
		else if (strcmp(k, "--manifest-sha256") == 0)
			man_sha = v;
		else if (strcmp(k, "--src") == 0)
			add_src(srcs, &nsrcs, v);
		else if (strcmp(k, "--srcs-file") == 0)
			read_srcs(v, srcs, &nsrcs);
		else
			usage();
	}
	manifest_t man;
	if (man_path) {
		if (!man_sha || nsrcs != 0)
			usage();
		manifest_load(&man, man_path);
		g_man = &man;
		g_man_path = man_path;
		g_man_sha = man_sha;
		for (size_t i = 0; i < man.src.n; i++)
			add_src(srcs, &nsrcs, man.src.v[i]);
	} else if (man_sha) {
		usage();
	}
	if (!kernel || !kbuild || !tbl || !rev || !out || nsrcs == 0)
		usage();

	/* Rutas absolutas antes de cualquier chdir. */
	char kroot[PATH_MAX], kb[PATH_MAX], outabs[PATH_MAX];
	if (!realpath(kernel, kroot) || !realpath(kbuild, kb))
		die("%s", "--kernel o --kbuild no existe");
	char cwd[PATH_MAX] = "";
	if (out[0] != '/' && !getcwd(cwd, sizeof cwd))
		die("%s", "no se puede leer el directorio actual");
	if (snprintf(outabs, sizeof outabs, "%s%s%s", cwd, cwd[0] ? "/" : "", out) >= (int)sizeof outabs)
		die("ruta demasiado larga: %s", out);

	read_tbl(tbl);
	if (g_man) {
		/* Con manifiesto, sólo las syscalls que matchean algún patrón; cada patrón tiene que servir. */
		for (size_t i = 0; i < g_nsys; i++)
			g_sys[i].wanted = false;
		for (size_t p = 0; p < man.syscall.n; p++) {
			bool hit = false;
			for (size_t i = 0; i < g_nsys; i++)
				if (fnmatch(man.syscall.v[p], g_sys[i].name, 0) == 0)
					g_sys[i].wanted = hit = true;
			if (!hit)
				dief("el patrón `syscall %s` del manifiesto no matchea ninguna syscall de la tabla",
				     man.syscall.v[p]);
		}
		macros_init(&man, kroot);
	}
	CXCompilationDatabase_Error dberr;
	CXCompilationDatabase db = clang_CompilationDatabase_fromDirectory(kb, &dberr);
	if (dberr != CXCompilationDatabase_NoError)
		die("no hay compile_commands.json en %s", kb);

	(void)fprintf(stderr, "==> extrayendo de %d archivos del kernel\n", nsrcs);
	for (int i = 0; i < nsrcs; i++)
		process(db, kroot, kb, srcs[i], true);
	if (g_man)
		for (size_t i = 0; i < man.tu.n; i++)
			process(db, kroot, kb, man.tu.v[i], false);
	if (g_man)
		macros_finish();
	clang_CompilationDatabase_dispose(db);
	emit(outabs, rev, config, srcs, nsrcs);
	for (int i = 0; i < nsrcs; i++)
		free(srcs[i]);
	if (g_man)
		manifest_free(&man);
	return 0;
}
