/* El análisis de recursos (an_model.h) sobre modelos armados a mano: sumideros, propagación por las
 * llamadas hasta el punto fijo, casts a puntero y la clasificación de los retornos. */
#include <stdlib.h>

#include "an_model.h"
#include "tap.h"

static const bool INTS[AN_MAX_PARAMS] = {};
static const bool PTRS[AN_MAX_PARAMS] = { true, true, true, true, true, true, true, true,
	                                  true, true, true, true, true, true, true, true };

static bool solve(an_model_t *m)
{
	char err[256];
	bool r = an_solve(m, 100, err, sizeof err);
	if (!r)
		diag("an_solve: %s", err);
	return r;
}

static void sumideros(void)
{
	diag("cada sumidero marca el argumento que corresponde, con su evidencia");
	static const struct {
		const char *fn;
		int arg;
		unsigned flags;
	} S[] = {
		{ "copy_from_user", 1, PF_IN },
		{ "_copy_from_user", 1, PF_IN },
		{ "copy_to_user", 0, PF_OUT },
		{ "_copy_to_user", 0, PF_OUT },
		{ "copy_struct_from_user", 2, PF_IN },
		{ "clear_user", 0, PF_OUT },
		{ "import_iovec", 1, PF_IN },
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
	/* El parámetro i del llamador va en el argumento 3-i del sumidero: así se ve qué argumento se marca. */
	static const int ARGS[] = { 3, 2, 1, 0 };
	for (size_t k = 0; k < sizeof S / sizeof *S; k++) {
		an_model_t m = {};
		an_func_t *f = an_at(&m, an_func(&m, "f", 4, INTS));
		an_call(f, S[k].fn, 4, ARGS);
		int p = 3 - S[k].arg;
		bool c = f->s.flags[p] == S[k].flags && f->ncalls == 0 && f->s.evidence[p] &&
		         strcmp(f->s.evidence[p], S[k].fn) == 0;
		for (int i = 0; i < 4; i++)
			c &= i == p || f->s.flags[i] == 0;
		ok(c, "%s marca el argumento %d", S[k].fn, S[k].arg);
		an_model_free(&m);
	}

	an_model_t m = {};
	an_func_t *f = an_at(&m, an_func(&m, "f", 2, INTS));
	static const int A01[] = { 0, 1 };
	an_call(f, "copy_from_user", 1, A01);
	ok(f->s.flags[0] == 0 && f->s.flags[1] == 0, "un sumidero llamado con menos argumentos no marca nada");
	static const int NONE[] = { -1, -1, -1 };
	an_call(f, "copy_to_user", 3, NONE);
	ok(f->s.flags[0] == 0, "si el argumento no es un parámetro, no marca nada");
	an_call(f, "copy_to_user", 3, (const int[]){ 1, -1, -1 });
	an_call(f, "clear_user", 2, (const int[]){ 1, -1 });
	ok(f->s.flags[1] == PF_OUT && strcmp(f->s.evidence[1], "copy_to_user") == 0,
	   "la evidencia es el primer sumidero");
	an_call(f, "fd_install", 2, NONE);
	an_call(f, "get_unused_fd_flags", 1, NONE);
	ok(f->s.creates_fd && strcmp(f->s.creates_evidence, "fd_install") == 0 && f->ncalls == 0,
	   "fd_install crea un fd; no queda como arista");
	an_call(f, "otra", 2, A01);
	ok(f->ncalls == 1 && f->calls[0].argparam[1] == 1, "una función que no es sumidero queda como arista");
	int many[20];
	for (int i = 0; i < 20; i++)
		many[i] = -1;
	an_call(f, "muchos", 20, many);
	ok(f->calls[1].nargs == AN_MAX_PARAMS, "más de 16 argumentos se recortan");
	an_model_free(&m);
}

static void propagacion(void)
{
	diag("propagación por las llamadas");
	an_model_t m = {};
	/* g(int fd, char *buf) llama a f(buf, fd); f(char *dst, int n) hace copy_from_user(k, dst, n). */
	size_t gi = an_func(&m, "g", 2, (const bool[]){ false, true });
	size_t fi = an_func(&m, "f", 2, (const bool[]){ true, false });
	an_call(an_at(&m, fi), "copy_from_user", 3, (const int[]){ -1, 0, 1 });
	an_call(an_at(&m, gi), "f", 2, (const int[]){ 1, 0 });
	ok(solve(&m), "converge");
	const summary_t *g = an_summary(&m, "g"), *f = an_summary(&m, "f");
	ok(f->flags[0] == PF_IN, "IN directo: el parámetro que va a copy_from_user");
	ok(g->flags[1] == PF_IN && strcmp(g->evidence[1], "f") == 0, "IN a través de una llamada, con f de evidencia");
	ok(g->flags[0] == 0, "el otro parámetro no");
	ok(an_summary(&m, "h") == nullptr, "una función que no está no tiene resumen");
	ok(m.iterations == 2, "dos vueltas: una cambia, la otra confirma");
	an_model_free(&m);

	diag("un entero que el llamado usa como puntero");
	m = (an_model_t){};
	size_t ai = an_func(&m, "a", 1, INTS);
	size_t bi = an_func(&m, "b", 1, PTRS);
	an_call(an_at(&m, ai), "b", 1, (const int[]){ 0 });
	an_cast_to_ptr(an_at(&m, bi), 0);
	ok(an_at(&m, bi)->s.flags[0] == 0, "un cast a puntero sobre un parámetro que ya es puntero no marca nada");
	an_cast_to_ptr(an_at(&m, bi), -1);
	ok(solve(&m), "converge");
	ok(an_summary(&m, "a")->flags[0] == PF_HIDDEN_PTR, "el entero de a pasa a ser un puntero oculto");
	an_model_free(&m);
	m = (an_model_t){};
	an_func_t *c = an_at(&m, an_func(&m, "c", 1, INTS));
	an_cast_to_ptr(c, 0);
	ok(c->s.flags[0] == PF_HIDDEN_PTR && strcmp(c->s.evidence[0], "cast a puntero") == 0,
	   "un cast a puntero de un entero lo marca, con su evidencia");
	an_model_free(&m);

	diag("recursión");
	m = (an_model_t){};
	size_t ri = an_func(&m, "r", 1, PTRS);
	size_t si = an_func(&m, "s", 1, PTRS);
	an_call(an_at(&m, ri), "s", 1, (const int[]){ 0 });
	an_call(an_at(&m, si), "r", 1, (const int[]){ 0 });
	an_call(an_at(&m, si), "s", 1, (const int[]){ 0 }); /* recursión directa: se ignora */
	an_call(an_at(&m, si), "copy_to_user", 1, (const int[]){ 0 });
	an_call(an_at(&m, si), "fd_install", 0, nullptr);
	ok(solve(&m), "la recursión mutua converge");
	ok(an_summary(&m, "r")->flags[0] == PF_OUT && an_summary(&m, "s")->flags[0] == PF_OUT,
	   "las dos quedan con OUT");
	ok(an_summary(&m, "r")->creates_fd && strcmp(an_summary(&m, "r")->creates_evidence, "s") == 0,
	   "crear un fd se propaga, con el llamado de evidencia");
	an_model_free(&m);

	diag("sin converger, falla");
	m = (an_model_t){};
	char name[8], next[8];
	for (int i = 0; i < 6; i++) {
		(void)snprintf(name, sizeof name, "f%d", i);
		an_func(&m, name, 1, PTRS);
	}
	for (int i = 0; i < 5; i++) {
		(void)snprintf(next, sizeof next, "f%d", i + 1);
		an_call(an_at(&m, (size_t)i), next, 1, (const int[]){ 0 });
	}
	an_call(an_at(&m, 5), "copy_to_user", 1, (const int[]){ 0 });
	char err[256];
	ok(!an_solve(&m, 3, err, sizeof err) && strcmp(err, "el análisis no convergió en 3 iteraciones") == 0,
	   "una cadena de 6 funciones no converge en 3 vueltas");
	an_model_free(&m);
	m = (an_model_t){};
	for (int i = 0; i < 6; i++) {
		(void)snprintf(name, sizeof name, "f%d", i);
		an_func(&m, name, 1, PTRS);
	}
	for (int i = 0; i < 5; i++) {
		(void)snprintf(next, sizeof next, "f%d", i + 1);
		an_call(an_at(&m, (size_t)i), next, 1, (const int[]){ 0 });
	}
	an_call(an_at(&m, 5), "copy_to_user", 1, (const int[]){ 0 });
	ok(an_solve(&m, 100, err, sizeof err) && an_summary(&m, "f0")->flags[0] == PF_OUT,
	   "con vueltas suficientes converge y llega a la primera");
	an_model_free(&m);
}

/* Una función `name` sin parámetros cuyo único return es lo que arma `build`. */
static an_func_t *fn(an_model_t *m, const char *name)
{
	return an_at(m, an_func(m, name, 0, INTS));
}

static void retornos(void)
{
	diag("la clase de los retornos");
	an_model_t m = {};
	an_func_t *f;
	f = fn(&m, "fd");
	an_ret(f, an_callnode(f, "get_unused_fd_flags"), false);
	an_ret(f, an_leaf(f, AN_ERR), false);
	f = fn(&m, "otro");
	an_ret(f, an_leaf(f, AN_OTHER), false);
	f = fn(&m, "err");
	an_ret(f, an_callnode(f, "PTR_ERR"), false);
	f = fn(&m, "externa");
	an_ret(f, an_callnode(f, "desconocida"), false);
	f = fn(&m, "local");
	an_ret(f, an_callnode(f, "err"), false); /* sólo devuelve errores: es error */
	f = fn(&m, "via_fd");
	an_ret(f, an_callnode(f, "fd"), false);
	f = fn(&m, "cond");
	an_ret(f, an_cond(f, an_callnode(f, "anon_inode_getfd"), an_leaf(f, AN_OTHER)), false);
	f = fn(&m, "var");
	int v = an_newvar(f);
	an_assign(f, v, an_callnode(f, "receive_fd"));
	an_assign(f, v, an_leaf(f, AN_ERR));
	an_ret(f, an_varnode(f, v), false);
	f = fn(&m, "sinasig");
	an_ret(f, an_varnode(f, -1), false);
	an_ret(f, -1, false);
	f = fn(&m, "guardado");
	an_ret(f, -1, true); /* `if (err) return err;` */
	an_ret(f, an_leaf(f, AN_FD), false);
	f = fn(&m, "hondo");
	int n = an_callnode(f, "anon_inode_getfd");
	for (int i = 0; i < 9; i++)
		n = an_cond(f, n, n);
	an_ret(f, n, false);
	f = fn(&m, "justo");
	n = an_callnode(f, "anon_inode_getfd");
	for (int i = 0; i < 8; i++)
		n = an_cond(f, n, n);
	an_ret(f, n, false);
	f = fn(&m, "ciclo");
	int a = an_newvar(f), b = an_newvar(f);
	an_assign(f, a, an_varnode(f, b));
	an_assign(f, b, an_varnode(f, a));
	an_ret(f, an_varnode(f, a), false);
	fn(&m, "nada");
	ok(solve(&m), "converge");
	static const struct {
		const char *fn;
		bool ret_fd, ret_other;
		const char *why;
	} R[] = {
		{ "fd", true, false, "get_unused_fd_flags o un error: devuelve un fd nuevo" },
		{ "otro", false, true, "devuelve otra cosa" },
		{ "err", false, false, "PTR_ERR es un error" },
		{ "externa", false, true, "una función externa desconocida es otra cosa" },
		{ "local", false, false, "una función del TU que sólo devuelve errores es un error" },
		{ "via_fd", true, false, "una función del TU que devuelve un fd: fd" },
		{ "cond", true, true, "?: une las dos ramas" },
		{ "var", true, false, "una variable une lo que se le asigna" },
		{ "sinasig", false, true, "una variable sin asignaciones, o un return sin expresión, es otra cosa" },
		{ "guardado", true, false, "el return guardado por su if es la rama de error" },
		{ "hondo", false, true, "más de 8 niveles es otra cosa" },
		{ "justo", true, false, "8 niveles todavía se siguen" },
		{ "ciclo", false, true, "un ciclo entre variables corta por la profundidad" },
		{ "nada", false, false, "sin returns, nada" },
	};
	for (size_t i = 0; i < sizeof R / sizeof *R; i++) {
		const summary_t *s = an_summary(&m, R[i].fn);
		if (!ok(s && s->ret_fd == R[i].ret_fd && s->ret_other == R[i].ret_other, "%s: %s", R[i].fn, R[i].why))
			diag("  ret_fd=%d ret_other=%d", s ? s->ret_fd : -1, s ? s->ret_other : -1);
	}
	an_model_free(&m);

	diag("la clasificación de los retornos también tiene un límite de vueltas");
	m = (an_model_t){};
	for (int i = 0; i < 4; i++) {
		char name[8], next[8];
		(void)snprintf(name, sizeof name, "q%d", i);
		(void)snprintf(next, sizeof next, "q%d", i + 1);
		f = fn(&m, name);
		an_ret(f, i == 3 ? an_leaf(f, AN_OTHER) : an_callnode(f, next), false);
	}
	char err[256];
	ok(!an_solve(&m, 2, err, sizeof err) && strcmp(err, "la clasificación del retorno no convergió") == 0,
	   "una cadena de retornos más larga que las vueltas falla");
	an_model_free(&m);
}

int main(void)
{
	sumideros();
	propagacion();
	retornos();
	return tap_done();
}
