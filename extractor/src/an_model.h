/* an_model.h — el modelo del análisis de recursos, sin cursores, y su propagación hasta un punto fijo.
 *
 * Los tipos no dicen que openat crea un fd ni que close lo consume. Los cuerpos sí: llaman a fd_install /
 * get_unused_fd_flags, a file_close_fd, a fdget… El adaptador (analysis.c) recorre cada cuerpo con libclang
 * y lo deja acá como un modelo: qué llama cada función (y qué parámetro suyo pasa en cada argumento), qué
 * enteros convierte en punteros, y de dónde salen sus valores de retorno. Este módulo aplica la tabla de
 * sumideros (las funciones del kernel cuyo significado se conoce) y propaga los resúmenes por las
 * llamadas del TU hasta un punto fijo.
 */
#pragma once
#include <stddef.h>

enum : unsigned {
	PF_IN = 1u << 0,         /* el kernel lee esa memoria de userspace */
	PF_OUT = 1u << 1,        /* el kernel escribe esa memoria de userspace */
	PF_STRING = 1u << 2,     /* string terminado en NUL (getname, strncpy_from_user) */
	PF_FD_BORROW = 1u << 3,  /* el número es un fd que se usa y se devuelve (fdget) */
	PF_FD_CONSUME = 1u << 4, /* el número es un fd que se cierra (file_close_fd) */
	PF_HIDDEN_PTR = 1u << 5, /* entero que el kernel convierte en puntero */
};

#define AN_MAX_PARAMS 16

typedef struct {
	unsigned flags[AN_MAX_PARAMS];
	char *evidence[AN_MAX_PARAMS]; /* primera función sumidero que dio cada flag */
	bool creates_fd;               /* efecto: instala un fd en algún camino */
	char *creates_evidence;
	/* Valor de retorno. "Crea un fd" no es "devuelve un fd": fork crea un pidfd y
	 * devuelve un pid; pipe2 crea dos fds y devuelve 0. Se clasifica cada `return`:
	 *   ret_fd    — algún return devuelve un fd recién creado
	 *   ret_other — algún return devuelve algo que no es fd ni error (0, un pid…) */
	bool ret_fd;
	bool ret_other;
} summary_t;

/* La clase de un valor de retorno. */
enum : unsigned { AN_FD = 1, AN_ERR = 2, AN_OTHER = 4 };

/* De dónde sale un valor que se devuelve, como grafo: una hoja con su clase ya sabida (un literal, un
 * bloque `({ … fd_install … })`), una llamada (su clase sale del resumen del llamado), un `?:` o una
 * variable local (la unión de lo que se le asigna). */
typedef enum { AN_V_LEAF, AN_V_CALL, AN_V_COND, AN_V_VAR } an_vkind_t;

typedef struct {
	an_vkind_t k;
	unsigned leaf; /* AN_V_LEAF: AN_FD, AN_ERR o AN_OTHER */
	char *callee;  /* AN_V_CALL */
	int a, b;      /* AN_V_COND: nodos de las dos ramas (-1: sin rama) */
	int var;       /* AN_V_VAR: índice de la variable (-1: sin asignaciones) */
} an_vnode_t;

typedef struct {
	int *rhs; /* nodos asignados a la variable */
	size_t n, cap;
} an_var_t;

typedef struct {
	int node;     /* -1: sin expresión */
	bool guarded; /* `return v;` bajo un `if` cuya condición prueba v: es la rama de error */
} an_ret_t;

typedef struct {
	char *callee;
	int callee_idx; /* función definida en el TU; -1 si es externa */
	int nargs;
	int argparam[AN_MAX_PARAMS]; /* qué parámetro del llamador va en cada argumento (-1: otra expresión) */
} an_call_t;

typedef struct {
	char *name;
	int nparams;
	bool param_is_ptr[AN_MAX_PARAMS];
	an_call_t *calls;
	size_t ncalls, capcalls;
	an_vnode_t *nodes;
	size_t nnodes, capnodes;
	an_var_t *vars;
	size_t nvars, capvars;
	an_ret_t *rets;
	size_t nrets, caprets;
	summary_t s;
} an_func_t;

typedef struct {
	an_func_t *funcs;
	size_t nfuncs, capfuncs;
	int *slots; /* tabla hash nombre → índice (la arma an_solve) */
	size_t nslots;
	int iterations;
} an_model_t;

/* Agrega una función definida en el TU (hasta AN_MAX_PARAMS parámetros) y devuelve su índice. */
size_t an_func(an_model_t *m, const char *name, int nparams, const bool *param_is_ptr);
an_func_t *an_at(an_model_t *m, size_t i);

/* Una llamada de f a `callee`, con el parámetro de f que va en cada argumento. Si el llamado es un
 * sumidero o crea un fd, marca a f y no se propaga a través de su cuerpo; si no, queda como arista. */
void an_call(an_func_t *f, const char *callee, int nargs, const int *argparam);
/* El parámetro p de f, si es entero, se convierte en puntero (un cast). */
void an_cast_to_ptr(an_func_t *f, int p);

/* El grafo de los retornos: cada función devuelve el índice del nodo nuevo. */
int an_leaf(an_func_t *f, unsigned cls);
int an_callnode(an_func_t *f, const char *callee);
int an_cond(an_func_t *f, int a, int b);
int an_varnode(an_func_t *f, int var);
int an_newvar(an_func_t *f);
void an_assign(an_func_t *f, int var, int node);
void an_ret(an_func_t *f, int node, bool guarded);

/* Propaga los resúmenes hasta un punto fijo (a lo sumo max_iter vueltas) y clasifica los retornos.
 * false si no converge, con el motivo en err. */
bool an_solve(an_model_t *m, int max_iter, char *err, size_t n);
/* Resumen de una función definida en el modelo, o nullptr. Vale después de an_solve. */
const summary_t *an_summary(const an_model_t *m, const char *fn);
void an_model_free(an_model_t *m);
