/* cexpr.h — el evaluador de enteros de C del extractor.
 *
 * Valores con su tipo C (tamaño y signo, LP64 de x86_64), literales enteros y de carácter, la expansión de
 * macros como texto y el parser de expresiones (precedencia, `?:`, casts y `sizeof`). Es propio y no usa
 * clang para evaluar: la comparación posterior con clang tiene que ser independiente de él.
 *
 * No conoce libclang. Lo que sale del TU entra por dos interfaces que llena el que llama: la tabla de
 * macros (nombre → parámetros y tokens del cuerpo) y el resolvedor de tipos (typedef o tag → tamaño y
 * signo). El adaptador de libclang (macros.c) las llena desde los cursores; las pruebas, a mano.
 *
 * Las fallas cortan con longjmp a `c->jb` y dejan el motivo en `c->err`: el que llama hace
 * `if (setjmp(c.jb)) { ... c.err ... }` antes de evaluar. Las funciones de valores y de literales no
 * cortan: devuelven false con el mensaje.
 */
#pragma once
#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>

#include "json.h"

#define CEXPR_ERR_MAX 384

/* Un valor entero de C: los bits extendidos a 64 según el signo, y su tipo (tamaño 1, 2, 4 u 8). */
typedef struct {
	uint64_t bits;
	bool uns;
	int size;
} cval_t;

/* Lleva bits a un tipo de `size` bytes: trunca y extiende el signo si el tipo es con signo. */
uint64_t cval_norm(uint64_t bits, int size, bool uns);
/* Conversión a otro tipo entero (un cast). */
cval_t cval_conv(cval_t v, int size, bool uns);
/* Las conversiones aritméticas usuales (C23 6.3.1.8) sobre los dos operandos, con la promoción entera. */
void cval_usual(cval_t *a, cval_t *b);
/* Un operador binario (`+`, `<<`, `==`, `&&`…). false si C lo deja indefinido o no es constante: división
 * por cero, desplazamiento negativo o fuera de rango. */
bool cval_bin(const char *op, cval_t a, cval_t b, cval_t *out, char *err, size_t n);
/* Un operador unario: `-`, `+`, `~` o `!`. */
cval_t cval_un(const char *op, cval_t a);

/* Un literal entero de C (decimal, octal, hexadecimal o binario, con sufijos U y L), con el tipo que le da
 * C23 6.4.4.1 en LP64. */
bool c_int_literal(const char *s, cval_t *out, char *err, size_t n);
/* Un literal de carácter de C (`'a'`, `'\n'`, `'\xff'`, `'\0'`): un int. */
bool c_char_literal(const char *s, cval_t *out, char *err, size_t n);

/* ── La tabla de macros ── */

typedef struct {
	const char *name;
	bool funclike;
	bool avail; /* false: no se pudo leer el cuerpo (p. ej. una macro de la línea de comandos) */
	bool variadic;
	char *const *params;
	size_t nparams;
	char *const *body; /* los tokens después del nombre y los parámetros */
	size_t nbody;
} cmacro_t;

typedef struct {
	void *ctx;
	/* La macro con ese nombre (con el cuerpo ya leído), o nullptr si no es una macro. */
	const cmacro_t *(*find)(void *ctx, const char *name);
} cmacros_t;

/* ── El resolvedor de tipos ── */

typedef struct {
	int size;
	bool uns;
	bool intlike;       /* se puede usar como destino de un cast */
	bool is_rec;        /* struct o union */
	bool is_bool;       /* _Bool: un cast da 0 o 1 */
	const char *record; /* el tag, si es una struct/union con nombre; si no, nullptr */
} cty_t;

typedef enum {
	CTY_OK,
	CTY_UNKNOWN,     /* no hay un typedef o un tag con ese nombre en el TU */
	CTY_NO_SIZE,     /* el tipo no tiene tamaño (incompleto) */
	CTY_UNSUPPORTED, /* existe, pero no es un tipo que el evaluador sepa usar */
} cty_status_t;

typedef struct {
	void *ctx;
	bool (*has_typedef)(void *ctx, const char *name);
	/* `record` en *out vale hasta la próxima llamada: el evaluador lo copia. */
	cty_status_t (*typedef_type)(void *ctx, const char *name, cty_t *out);
	cty_status_t (*tag_type)(void *ctx, const char *tag, cty_t *out);
} ctypes_t;

/* ── El árbol de una expresión ── */

typedef struct expr expr_t;
struct expr {
	enum { E_INT, E_PARAM, E_BIN, E_UN } k;
	uint64_t bits;  /* E_INT: valor, extendido a 64 bits según signo */
	bool uns;       /* E_INT */
	int size;       /* E_INT: 1, 2, 4 u 8 */
	char *name;     /* E_PARAM */
	const char *op; /* E_BIN, E_UN: literal estático */
	expr_t *l, *r;
};

typedef struct {
	const char **v;
	size_t n, cap;
} ctoks_t;

typedef struct {
	jmp_buf jb;
	char err[CEXPR_ERR_MAX];
	void **allocs;
	size_t nal, capal;
	ctoks_t **tl;
	size_t ntl, captl;
	const char *const *params; /* parámetros de la macro que se evalúa (son parte del texto) */
	size_t nparams;
	const cmacros_t *macros; /* puede ser nullptr: ninguna macro */
	const ctypes_t *types;   /* puede ser nullptr: ningún typedef ni tag */
	int unevaluated;         /* >0: adentro de un operando que C no evalúa (`0 && x`): no se corta por 1/0 */
} cexpr_t;

void cexpr_init(cexpr_t *c, const cmacros_t *macros, const ctypes_t *types, const char *const *params, size_t nparams);
/* Libera todo lo que se pidió durante la evaluación (árboles y listas de tokens). */
void cexpr_free(cexpr_t *c);
[[noreturn]] void cexpr_fail(cexpr_t *c, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
/* Memoria que se libera con cexpr_free (también si la evaluación corta). */
void *cexpr_alloc(cexpr_t *c, size_t n);
void cexpr_own(cexpr_t *c, void *p);
ctoks_t *cexpr_toks(cexpr_t *c);
void ctoks_push(ctoks_t *t, const char *s);

/* El índice del `)` que cierra el `(` de b[i], o SIZE_MAX. */
size_t ctok_match_paren(char *const *b, size_t i, size_t hi);
bool ctok_is_ident(const char *s);

/* Sustituye las macros en `in` (como el preprocesador, sin `#` ni `##` ni variádicas) y deja el texto
 * en `out`. Los parámetros de la macro que se evalúa no se sustituyen. */
void cexpr_expand(cexpr_t *c, ctoks_t *out, char *const *in, size_t n);
/* Expande y evalúa una lista de tokens como expresión completa. El resultado es E_INT si no depende de
 * parámetros. */
expr_t *cexpr_eval(cexpr_t *c, char *const *in, size_t n);
/* Expande y lee una lista de tokens como un nombre de tipo (el tercer argumento de `_IOWR`). `kind` es
 * el nombre de la macro, para el mensaje. */
void cexpr_type(cexpr_t *c, char *const *in, size_t n, const char *kind, cty_t *out);
expr_t *cexpr_int(cexpr_t *c, cval_t v);
cval_t cexpr_val(const expr_t *e);

/* Copia persistente de un árbol (fuera de cexpr_t), comparación, JSON y liberación. */
expr_t *expr_dup(const expr_t *e);
bool expr_eq(const expr_t *a, const expr_t *b);
void expr_emit(json_t *j, const char *key, const expr_t *e);
void expr_free(expr_t *e);
