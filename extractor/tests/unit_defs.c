/* Constantes, ioctls y macros salteadas (defs.h), con una tabla de macros y un resolvedor armados a mano.
 * Los valores de los ioctls salen de la codificación de _IOC del kernel: _IOC_NONE 0, _IOC_WRITE 1,
 * _IOC_READ 2 (include/uapi/asm-generic/ioctl.h). */
#include <stdlib.h>

#include "ctest.h"
#include "defs.h"
#include "tap.h"

static const char *const HEADERS[] = { "include/uapi/x.h", "include/uapi/y.h" };

static const mdef_t D[] = {
	{ .name = "_IOC_NONE", .body = "0U" },
	{ .name = "_IOC_WRITE", .body = "1U" },
	{ .name = "_IOC_READ", .body = "2U" },
	/* ioctls */
	{ .name = "X_IOC", .body = "_IOWR ( 'd' , 3 , struct x )" },
	{ .name = "X_IOC_OTRO", .body = "_IOWR ( 'd' , 4 , struct x )" },
	{ .name = "DRM_IOCTL_BASE", .body = "'d'" },
	{ .name = "DRM_IOWR", .params = "nr type", .body = "_IOWR ( DRM_IOCTL_BASE , nr , type )" },
	{ .name = "DRM_IOCTL_X", .body = "DRM_IOWR ( 0xBC , struct x )" },
	{ .name = "Y_IOC", .body = "_IOC ( _IOC_READ , 'a' , 1 , 8 )" },
	{ .name = "Z_IO", .body = "_IO ( 'z' , 7 )" },
	{ .name = "P_IOR", .params = "n", .body = "_IOR ( 'p' , n , u64 )" },
	{ .name = "W_PAREN", .body = "( ( _IOW ( 'w' , 1 , s32 ) ) )" },
	{ .name = "_IOR_X", .params = "a b c", .body = "_IOC ( 1 , a , b , c )" },
	{ .name = "IOW_POCOS", .body = "_IOW ( 'a' , 1 )" },
	{ .name = "IOW_VACIO", .body = "_IOW ( 'a' , , int )" },
	{ .name = "IOW_NOTIPO", .body = "_IOW ( 'a' , 1 , 5 )" },
	{ .name = "IOW_SOBRA", .body = "_IOW ( 'a' , 1 , int 5 )" },
	{ .name = "IO_MUCHOS", .body = "_IO ( 1 , 2 , 3 , 4 , 5 , 6 , 7 , 8 , 9 )" },
	{ .name = "W_HASH", .params = "x", .body = "_IO ( 'a' , # x )" },
	{ .name = "USA_HASH", .body = "W_HASH ( 1 )" },
	{ .name = "USA_DRM_POCOS", .body = "DRM_IOWR ( 1 )" },
	{ .name = "USA_DRM_VACIO", .body = "DRM_IOWR ( , struct x )" },
	{ .name = "W_MUCHOS", .params = "a b c d e f g h i", .body = "_IO ( a , b )" },
	{ .name = "USA_W_MUCHOS", .body = "W_MUCHOS ( 1 , 2 , 3 , 4 , 5 , 6 , 7 , 8 , 9 )" },
	/* constantes */
	{ .name = "C1", .body = "1 << 4" },
	{ .name = "C1_OTRO", .body = "2" },
	{ .name = "NEG", .body = "- 1" },
	{ .name = "BIG", .body = "~ 0UL" },
	{ .name = "NOTIO", .params = "x", .body = "x + 1" },
	{ .name = "USA_NOTIO", .body = "NOTIO ( 1 )" },
	/* salteadas */
	{ .name = "FUNC", .params = "x", .body = "x + 1" },
	{ .name = "VACIA", .body = "" },
	{ .name = "VARIADICA", .params = "", .body = "1", .variadic = true },
	{ .name = "ILEGIBLE", .body = "1", .unavailable = true },
	{ .name = "BAD", .body = "foo + 1" },
};

static mtab_t g_t;

static const cmacro_t *M(const char *name)
{
	return g_t.iface.find(g_t.iface.ctx, name);
}

/* Procesa la macro `name` como si se llamara `as` (para ver dos definiciones del mismo nombre). */
static bool run_as(defs_t *d, const char *name, const char *as, int hdr, unsigned line, const char *tu, char *err,
                   size_t n)
{
	cmacro_t m = *M(name);
	m.name = as;
	return defs_macro(d, &m, hdr, line, tu, &g_t.iface, &TEST_TYPES, err, n);
}

static bool run(defs_t *d, const char *name, unsigned line, char *err, size_t n)
{
	return run_as(d, name, name, 0, line, "a.c", err, n);
}

typedef void (*emit_fn)(const defs_t *, json_t *);

/* El JSON de un array de defs (dentro de un objeto), como texto: del que llama (free). */
static char *emit(const defs_t *d, emit_fn fn)
{
	char *buf = nullptr;
	size_t len = 0;
	FILE *f = open_memstream(&buf, &len);
	json_t j;
	json_init(&j, f);
	json_obj_begin(&j, nullptr);
	fn(d, &j);
	json_obj_end(&j);
	(void)fclose(f);
	return buf;
}

static void skipped(const defs_t *d, const char *name, const char *why)
{
	char *s = emit(d, defs_emit_skipped);
	char want[512];
	(void)snprintf(want, sizeof want, "\"name\": \"%s\",\n      \"header\": \"include/uapi/x.h\",\n", name);
	char *at = strstr(s, want);
	(void)snprintf(want, sizeof want, "\"why\": \"%s\"", why);
	bool c = at && strstr(at, want) &&
	         (!strstr(at + 1, "\"name\"") || strstr(at, want) < strstr(at + 1, "\"name\""));
	if (!ok(c, "`%s` queda salteada: %s", name, why))
		diag("%s", s);
	free(s);
}

static void ioctls(void)
{
	diag("ioctls");
	char err[2048] = "";
	defs_t *d = defs_new(HEADERS);
	ok(run(d, "X_IOC", 10, err, sizeof err), "_IOWR con una struct");
	char *s = emit(d, defs_emit_ioctls);
	is_str(s,
	       "{\n"
	       "  \"ioctls\": [\n"
	       "    {\n"
	       "      \"name\": \"X_IOC\",\n"
	       "      \"header\": \"include/uapi/x.h\",\n"
	       "      \"line\": 10,\n"
	       "      \"c\": \"_IOWR ( 'd' , 3 , struct x )\",\n"
	       "      \"macro\": \"_IOWR\",\n"
	       "      \"params\": [],\n"
	       "      \"dir\": {\n"
	       "        \"int\": 3\n"
	       "      },\n"
	       "      \"type\": {\n"
	       "        \"int\": 100\n"
	       "      },\n"
	       "      \"nr\": {\n"
	       "        \"int\": 3\n"
	       "      },\n"
	       "      \"size\": {\n"
	       "        \"int\": 16\n"
	       "      },\n"
	       "      \"arg\": {\n"
	       "        \"c\": \"struct x\",\n"
	       "        \"record\": \"x\",\n"
	       "        \"size\": 16\n"
	       "      }\n"
	       "    }\n"
	       "  ]\n"
	       "}\n",
	       "_IOWR('d', 3, struct x): dir READ|WRITE, type 'd', nr 3, size de la struct");
	free(s);

	ok(run_as(d, "X_IOC", "X_IOC", 0, 10, "b.c", err, sizeof err) && defs_n_ioctls(d) == 1,
	   "el mismo ioctl visto desde otro TU se emite una vez");
	ok(!run_as(d, "X_IOC_OTRO", "X_IOC", 0, 20, "b.c", err, sizeof err),
	   "el mismo ioctl con otra definición falla");
	is_str(err,
	       "el ioctl `X_IOC` tiene definiciones distintas: include/uapi/x.h:10 (a.c) `_IOWR ( 'd' , 3 , struct x "
	       ")` "
	       "y include/uapi/x.h:20 (b.c) `_IOWR ( 'd' , 4 , struct x )`",
	       "el mensaje nombra las dos definiciones");
	defs_free(d);

	d = defs_new(HEADERS);
	ok(run(d, "DRM_IOCTL_X", 1, err, sizeof err), "un envoltorio como DRM_IOWR");
	ok(run(d, "Y_IOC", 2, err, sizeof err), "_IOC solo");
	ok(run(d, "Z_IO", 3, err, sizeof err), "_IO");
	ok(run(d, "P_IOR", 4, err, sizeof err), "un ioctl con parámetros");
	ok(run(d, "W_PAREN", 5, err, sizeof err), "un ioctl entre paréntesis");
	ok(defs_n_ioctls(d) == 5 && defs_n_skipped(d) == 0, "cinco ioctls, ninguno salteado");
	s = emit(d, defs_emit_ioctls);
	ok(strstr(s, "\"c\": \"_IOWR ( DRM_IOCTL_BASE , 0xBC , struct x )\",\n      \"macro\": \"_IOWR\"") != nullptr,
	   "el envoltorio emite el cuerpo con los parámetros sustituidos");
	ok(strstr(s, "\"nr\": {\n        \"int\": 188\n      }") != nullptr, "DRM_IOCTL_X: nr 0xBC");
	ok(strstr(s, "\"macro\": \"_IOC\",\n      \"params\": [],\n      \"dir\": {\n        \"int\": 2\n      },\n"
	             "      \"type\": {\n        \"int\": 97\n      },\n      \"nr\": {\n        \"int\": 1\n      },\n"
	             "      \"size\": {\n        \"int\": 8\n      },\n      \"arg\": null") != nullptr,
	   "_IOC(_IOC_READ, 'a', 1, 8): los cuatro campos como están, sin argumento");
	ok(strstr(s,
	          "\"macro\": \"_IO\",\n      \"params\": [],\n      \"dir\": {\n        \"int\": 0\n      },\n"
	          "      \"type\": {\n        \"int\": 122\n      },\n      \"nr\": {\n        \"int\": 7\n      },\n"
	          "      \"size\": {\n        \"int\": 0\n      },\n      \"arg\": null") != nullptr,
	   "_IO('z', 7): dir NONE, size 0, sin argumento");
	ok(strstr(s, "\"params\": [\n        \"n\"\n      ],\n      \"dir\": {\n        \"int\": 2\n      },\n"
	             "      \"type\": {\n        \"int\": 112\n      },\n      \"nr\": {\n        \"param\": \"n\"\n"
	             "      },\n      \"size\": {\n        \"int\": 8\n      },\n      \"arg\": {\n"
	             "        \"c\": \"u64\",\n        \"record\": null,\n        \"size\": 8\n      }") != nullptr,
	   "_IOR('p', n, u64): nr queda como parámetro, el argumento no es una struct");
	ok(strstr(s, "\"c\": \"( ( _IOW ( 'w' , 1 , s32 ) ) )\"") != nullptr &&
	           strstr(s, "\"dir\": {\n        \"int\": 1\n      },\n      \"type\": {\n        \"int\": 119\n") !=
	                   nullptr,
	   "los paréntesis de afuera no importan");
	free(s);
	defs_free(d);

	diag("lo que parece un ioctl y no se puede leer queda salteado, con el motivo");
	d = defs_new(HEADERS);
	unsigned line = 1;
	static const char *const BAD[][2] = {
		{ "_IOR_X", "es la codificación de _IOC, no un ioctl concreto" },
		{ "IOW_POCOS", "no evaluable: `_IOW` con 2 argumentos (esperaba 3)" },
		{ "IOW_VACIO", "no evaluable: argumento vacío en `_IOW`" },
		{ "IOW_NOTIPO", "no evaluable: el tercer argumento de `_IOW` no es un tipo: `5`" },
		{ "IOW_SOBRA", "no evaluable: sobra `5` después del tipo" },
		{ "IO_MUCHOS", "no evaluable: `_IO` con demasiados argumentos" },
		{ "USA_HASH", "no evaluable: el envoltorio `W_HASH` usa `#` o `##`" },
		{ "USA_DRM_POCOS", "no evaluable: `DRM_IOWR` con 1 argumentos (esperaba 2)" },
		{ "USA_DRM_VACIO", "no evaluable: argumento vacío en `DRM_IOWR`" },
		{ "USA_W_MUCHOS", "no evaluable: `W_MUCHOS` con demasiados argumentos" },
	};
	for (size_t i = 0; i < sizeof BAD / sizeof *BAD; i++)
		run(d, BAD[i][0], line++, err, sizeof err);
	for (size_t i = 0; i < sizeof BAD / sizeof *BAD; i++)
		skipped(d, BAD[i][0], BAD[i][1]);
	ok(defs_n_ioctls(d) == 0, "ninguno quedó como ioctl");
	defs_free(d);
}

static void constantes(void)
{
	diag("constantes");
	char err[2048] = "";
	defs_t *d = defs_new(HEADERS);
	ok(run(d, "C1", 1, err, sizeof err), "una constante");
	ok(run(d, "NEG", 2, err, sizeof err), "una constante negativa");
	ok(run(d, "BIG", 3, err, sizeof err), "una constante sin signo de 64 bits");
	ok(run(d, "USA_NOTIO", 4, err, sizeof err) && defs_n_ioctls(d) == 0,
	   "una macro objeto que llama a una con parámetros que no es un ioctl es una constante");
	ok(defs_enum(d, "E_UNO", 1, 7, "a.c", (cval_t){ 1, true, 4 }, err, sizeof err), "un enumerador");
	char *s = emit(d, defs_emit_constants);
	is_str(s,
	       "{\n"
	       "  \"constants\": [\n"
	       "    {\n"
	       "      \"name\": \"C1\",\n"
	       "      \"value\": 16,\n"
	       "      \"unsigned\": false,\n"
	       "      \"size\": 4,\n"
	       "      \"c\": \"1 << 4\",\n"
	       "      \"header\": \"include/uapi/x.h\",\n"
	       "      \"line\": 1\n"
	       "    },\n"
	       "    {\n"
	       "      \"name\": \"NEG\",\n"
	       "      \"value\": -1,\n"
	       "      \"unsigned\": false,\n"
	       "      \"size\": 4,\n"
	       "      \"c\": \"- 1\",\n"
	       "      \"header\": \"include/uapi/x.h\",\n"
	       "      \"line\": 2\n"
	       "    },\n"
	       "    {\n"
	       "      \"name\": \"BIG\",\n"
	       "      \"value\": 18446744073709551615,\n"
	       "      \"unsigned\": true,\n"
	       "      \"size\": 8,\n"
	       "      \"c\": \"~ 0UL\",\n"
	       "      \"header\": \"include/uapi/x.h\",\n"
	       "      \"line\": 3\n"
	       "    },\n"
	       "    {\n"
	       "      \"name\": \"USA_NOTIO\",\n"
	       "      \"value\": 2,\n"
	       "      \"unsigned\": false,\n"
	       "      \"size\": 4,\n"
	       "      \"c\": \"NOTIO ( 1 )\",\n"
	       "      \"header\": \"include/uapi/x.h\",\n"
	       "      \"line\": 4\n"
	       "    },\n"
	       "    {\n"
	       "      \"name\": \"E_UNO\",\n"
	       "      \"value\": 1,\n"
	       "      \"unsigned\": true,\n"
	       "      \"size\": 4,\n"
	       "      \"c\": \"E_UNO\",\n"
	       "      \"header\": \"include/uapi/y.h\",\n"
	       "      \"line\": 7\n"
	       "    }\n"
	       "  ]\n"
	       "}\n",
	       "las constantes en JSON: valor, signo, tamaño, texto C y de dónde salen");
	free(s);
	ok(run_as(d, "C1", "C1", 0, 1, "b.c", err, sizeof err) && defs_n_constants(d) == 5,
	   "la misma constante vista desde otro TU se emite una vez");
	ok(!run_as(d, "C1_OTRO", "C1", 0, 9, "b.c", err, sizeof err), "la misma constante con otro valor falla");
	is_str(err,
	       "la macro `C1` tiene valores distintos: include/uapi/x.h:1 (a.c) vale `1 << 4` y include/uapi/x.h:9 "
	       "(b.c) "
	       "vale `2`",
	       "el mensaje nombra los dos valores");
	ok(!defs_enum(d, "E_UNO", 1, 7, "b.c", (cval_t){ 2, true, 4 }, err, sizeof err),
	   "un enumerador con otro valor también falla");
	ok(defs_enum(d, "E_UNO", 1, 7, "b.c", (cval_t){ 1, true, 4 }, err, sizeof err) && defs_n_constants(d) == 5,
	   "un enumerador repetido con el mismo valor no se duplica");
	defs_free(d);
}

static void salteadas(void)
{
	diag("macros salteadas");
	char err[2048] = "";
	defs_t *d = defs_new(HEADERS);
	run(d, "FUNC", 1, err, sizeof err);
	run(d, "VACIA", 2, err, sizeof err);
	run(d, "VARIADICA", 3, err, sizeof err);
	run(d, "ILEGIBLE", 4, err, sizeof err);
	run(d, "BAD", 5, err, sizeof err);
	skipped(d, "FUNC", "macro con parámetros que no es una invocación de _IO/_IOR/_IOW/_IOWR/_IOC");
	skipped(d, "VACIA", "cuerpo vacío");
	skipped(d, "VARIADICA", "macro variádica");
	skipped(d, "ILEGIBLE", "no se pudo leer el cuerpo de la macro");
	skipped(d, "BAD", "no evaluable: identificador desconocido `foo`");
	run_as(d, "BAD", "BAD", 0, 5, "b.c", err, sizeof err);
	ok(defs_n_skipped(d) == 5, "la misma macro salteada en dos TUs cuenta una vez");
	run_as(d, "BAD", "BAD", 0, 6, "b.c", err, sizeof err);
	ok(defs_n_skipped(d) == 6, "en otra línea es otra");
	/* Lo que un TU no pudo evaluar y otro sí, no queda salteado. */
	run_as(d, "C1", "BAD", 0, 7, "c.c", err, sizeof err);
	run_as(d, "X_IOC", "FUNC", 0, 8, "c.c", err, sizeof err);
	defs_finish(d);
	ok(defs_n_skipped(d) == 3, "defs_finish saca las que otro TU resolvió (constante o ioctl)");
	char *s = emit(d, defs_emit_skipped);
	ok(!strstr(s, "\"BAD\"") && !strstr(s, "\"FUNC\"") && strstr(s, "\"VACIA\""), "quedan las que nadie resolvió");
	free(s);
	defs_free(d);
	defs_free(nullptr);
}

int main(void)
{
	mtab_init(&g_t, D, sizeof D / sizeof *D);
	ioctls();
	constantes();
	salteadas();
	mtab_free(&g_t);
	return tap_done();
}
