/* El evaluador de enteros de C (cexpr.h): literales, caracteres, conversiones, precedencia, ?:, sizeof,
 * casts y la expansión de macros. Los valores esperados salen del estándar de C (C23) en LP64 de x86_64:
 * int 4 bytes, long 8, char con signo. */
#include <limits.h>

#include "ctest.h"
#include "tap.h"

static const cmacros_t *g_macros;
static const ctypes_t *g_types = &TEST_TYPES;

/* `src` vale `bits` con el tipo (size, uns). */
static void val(const char *src, uint64_t bits, int size, bool uns)
{
	cval_t v;
	char err[CEXPR_ERR_MAX] = "";
	bool r = eval_with(src, g_macros, g_types, nullptr, 0, &v, err, sizeof err);
	bool c = r && v.bits == bits && v.size == size && v.uns == uns;
	if (!ok(c, "`%s` vale %" PRId64 " (%s, %d bytes)", src, (int64_t)bits, uns ? "sin signo" : "con signo", size)) {
		if (r)
			diag("  obtuvo %" PRId64 " (%s, %d bytes)", (int64_t)v.bits, v.uns ? "sin signo" : "con signo",
			     v.size);
		else
			diag("  falló: %s", err);
	}
}

/* `src` no se puede evaluar, con exactamente este motivo. */
static void fails(const char *src, const char *why)
{
	cval_t v;
	char err[CEXPR_ERR_MAX] = "";
	bool r = eval_with(src, g_macros, g_types, nullptr, 0, &v, err, sizeof err);
	if (!ok(!r && strcmp(err, why) == 0, "`%s` falla: %s", src, why)) {
		if (r)
			diag("  no falló: vale %" PRId64, (int64_t)v.bits);
		else
			diag("  falló con otro motivo: %s", err);
	}
}

static void literales(void)
{
	diag("literales enteros: el tipo es el primero de la lista de C23 6.4.4.1 en que entra");
	val("0", 0, 4, false);
	val("42", 42, 4, false);
	val("0x7fffffff", 0x7fffffff, 4, false);
	val("0xffffffff", 0xffffffff, 4, true);  /* hexadecimal: unsigned int antes que long */
	val("2147483648", 2147483648, 8, false); /* decimal: long, nunca unsigned int */
	val("4294967295", 4294967295, 8, false);
	val("0x100000000", 0x100000000, 8, false);
	val("0xffffffffffffffff", UINT64_MAX, 8, true);
	val("9223372036854775807", INT64_MAX, 8, false);
	val("1U", 1, 4, true);
	val("1u", 1, 4, true);
	val("0x100000000U", 0x100000000, 8, true);
	val("1L", 1, 8, false);
	val("1UL", 1, 8, true);
	val("1lu", 1, 8, true);
	val("1LL", 1, 8, false);
	val("1ULL", 1, 8, true);
	val("1llu", 1, 8, true);
	val("017", 15, 4, false);
	val("00", 0, 4, false);
	val("0u", 0, 4, true);
	val("0b101", 5, 4, false);
	val("0B11", 3, 4, false);
	val("0XAbC", 0xabc, 4, false);
	fails("08", "dígito inválido en el literal `08`");
	fails("0b102", "dígito inválido en el literal `0b102`");
	fails("0x", "literal inválido `0x`");
	fails("0b", "literal inválido `0b`");
	fails("1uu", "sufijo inválido en el literal `1uu`");
	fails("1lll", "sufijo inválido en el literal `1lll`");
	fails("1e5", "el literal `1e5` no es un entero");
	fails("1.0", "el literal `1.0` no es un entero");
	fails("0x1g", "el literal `0x1g` no es un entero");
	fails("18446744073709551616", "el literal `18446744073709551616` no entra en 64 bits");
	fails("0x10000000000000000", "el literal `0x10000000000000000` no entra en 64 bits");
	/* `ll` tiene que ser `ll` o `LL`, junto: `lL`, `Ll` y `lul` no son sufijos de C (clang: "invalid suffix"). */
	fails("1lL", "sufijo inválido en el literal `1lL`");
	fails("1Ll", "sufijo inválido en el literal `1Ll`");
	fails("1lul", "sufijo inválido en el literal `1lul`");
}

static void caracteres(void)
{
	diag("literales de carácter: un int; char tiene signo en x86_64");
	val("'a'", 'a', 4, false);
	val("'\\n'", '\n', 4, false);
	val("'\\t'", '\t', 4, false);
	val("'\\r'", '\r', 4, false);
	val("'\\a'", '\a', 4, false);
	val("'\\b'", '\b', 4, false);
	val("'\\f'", '\f', 4, false);
	val("'\\v'", '\v', 4, false);
	val("'\\0'", 0, 4, false);
	val("'\\''", '\'', 4, false);
	val("'\\\\'", '\\', 4, false);
	val("'\"'", '"', 4, false);
	val("'\\\"'", '"', 4, false);
	val("'\\?'", '?', 4, false);
	val("'\\x41'", 0x41, 4, false);
	val("'\\x0041'", 0x41, 4, false);
	val("'\\xff'", (uint64_t)-1, 4, false);
	val("'\\101'", 0101, 4, false);
	val("'\\377'", (uint64_t)-1, 4, false);
	val("'\\1'", 1, 4, false);
	fails("'ab'", "literal de carácter multi-carácter `'ab'`");
	fails("'\\q'", "escape no soportado en `'\\q'`");
	fails("'\\x'", "escape inválido en `'\\x'`");
	fails("''", "literal de carácter no soportado `''`");
	fails("'a", "literal de carácter no soportado `'a`");
	/* Fuera de rango para un char (clang: "hex/octal escape sequence out of range"). */
	fails("'\\x100'", "escape hexadecimal fuera de rango en `'\\x100'`");
	fails("'\\x123456789abcdef01'", "escape hexadecimal fuera de rango en `'\\x123456789abcdef01'`");
	fails("'\\777'", "escape octal fuera de rango en `'\\777'`");
	fails("'\\400'", "escape octal fuera de rango en `'\\400'`");
	/* `\x` pide un dígito hexadecimal; strtoul aceptaba un signo adelante. */
	fails("'\\x+1'", "escape inválido en `'\\x+1'`");
	fails("'\\x-1'", "escape inválido en `'\\x-1'`");
}

static void conversiones(void)
{
	diag("conversiones aritméticas usuales y operadores");
	val("- 1U", 0xffffffff, 4, true);
	val("~ 0", (uint64_t)-1, 4, false);
	val("~ 0U", 0xffffffff, 4, true);
	val("~ 0UL", UINT64_MAX, 8, true);
	val("- 1 < 0U", 0, 4, false);  /* -1 pasa a unsigned int */
	val("- 1L < 0U", 1, 4, false); /* long representa todo unsigned int: queda con signo */
	val("- 1 < 0UL", 0, 4, false);
	val("( unsigned char ) - 1", 255, 1, true);
	val("( unsigned char ) - 1 + 0", 255, 4, false); /* promoción entera: unsigned char → int */
	val("( signed char ) 200", (uint64_t)-56, 1, false);
	val("( short ) 0x18000", (uint64_t)-32768, 2, false);
	val("( unsigned short ) - 1", 0xffff, 2, true);
	val("( _Bool ) 5", 1, 1, true);
	val("( unsigned ) - 1", 0xffffffff, 4, true);
	val("( long ) - 1", (uint64_t)-1, 8, false);
	val("( unsigned long long ) 1", 1, 8, true);
	val("( const int ) 3", 3, 4, false);
	val("1 << 31", (uint64_t)INT32_MIN, 4, false);
	val("1U << 31", 0x80000000, 4, true);
	val("1UL << 63", 0x8000000000000000, 8, true);
	val("- 8 >> 1", (uint64_t)-4, 4, false); /* desplazamiento aritmético (gcc y clang) */
	val("0x80000000 >> 31", 1, 4, true);
	val("7 / - 2", (uint64_t)-3, 4, false); /* C trunca hacia cero */
	val("7 % - 2", 1, 4, false);
	val("- 7 / 2", (uint64_t)-3, 4, false);
	val("- 7 % 2", (uint64_t)-1, 4, false);
	/* INT_MIN / -1 desborda: el valor es el que pliega clang (INT_MIN), sin trampa de la CPU. */
	val("( - 2147483647 - 1 ) / - 1", (uint64_t)INT32_MIN, 4, false);
	val("( - 2147483647 - 1 ) % - 1", 0, 4, false);
	val("( - 9223372036854775807L - 1 ) / - 1", (uint64_t)INT64_MIN, 8, false);
	val("7U / 2", 3, 4, true);
	val("7U % 4", 3, 4, true);
	val("0x7fffffff + 1", (uint64_t)INT32_MIN, 4, false);
	val("3 - 5", (uint64_t)-2, 4, false);
	val("3U - 5", 0xfffffffe, 4, true);
	val("6 * 7", 42, 4, false);
	val("6 & 3", 2, 4, false);
	val("6 | 3", 7, 4, false);
	val("6 ^ 3", 5, 4, false);
	val("1 == 1", 1, 4, false);
	val("1 != 1", 0, 4, false);
	val("2 <= 2", 1, 4, false);
	val("2 > 2", 0, 4, false);
	val("2 >= 3", 0, 4, false);
	val("! 0", 1, 4, false);
	val("! 5", 0, 4, false);
	val("+ 3", 3, 4, false);
	val("- 2147483648", (uint64_t)-2147483648LL, 8, false);
	val("2 && 3", 1, 4, false);
	val("0 || 0", 0, 4, false);
	val("0L || 5UL", 1, 4, false);
	fails("1 / 0", "división por cero en `/`");
	fails("1 % 0", "división por cero en `%`");
	fails("1 << 32", "desplazamiento fuera de rango en `<<`");
	fails("1L << 64", "desplazamiento fuera de rango en `<<`");
	fails("1 >> 32", "desplazamiento fuera de rango en `>>`");
	fails("1 << - 1", "desplazamiento negativo en `<<`");
	fails("1 = 2", "sobra `=` después de la expresión");
}

static void precedencia(void)
{
	diag("precedencia, asociatividad y ?:");
	val("1 + 2 * 3", 7, 4, false);
	val("( 1 + 2 ) * 3", 9, 4, false);
	val("10 - 3 - 2", 5, 4, false);
	val("2 * 3 % 4", 2, 4, false);
	val("100 / 10 / 5", 2, 4, false);
	val("1 << 2 + 1", 8, 4, false);
	val("1 | 2 ^ 3 & 4", 3, 4, false);
	val("1 < 2 == 1", 1, 4, false);
	val("0 == 0 < 1", 0, 4, false);
	val("1 || 0 && 0", 1, 4, false);
	val("- 1 * - 1", 1, 4, false);
	val("~ 1 + 1", (uint64_t)-1, 4, false);
	val("! 1 + 1", 1, 4, false);
	val("1 ? 2 : 3", 2, 4, false);
	val("0 ? 2 : 3", 3, 4, false);
	val("1 ? 2 : 0 ? 3 : 4", 2, 4, false);
	val("0 ? 2 : 0 ? 3 : 4", 4, 4, false);
	val("0 ? 1 : 2 + 3", 5, 4, false);
	val("1 ? - 1 : 0U", 0xffffffff, 4, true); /* el tipo de ?: sale de los dos operandos */
	val("0 ? 1 : 2L", 2, 8, false);
	fails("1 ?", "la expresión termina antes de tiempo");
	fails("1 ? 2", "se esperaba `:` y la expresión termina");
	fails("1 ? 2 3", "se esperaba `:` y está `3`");
	fails("( 1", "se esperaba `)` y la expresión termina");
	fails("1 +", "la expresión termina antes de tiempo");
	fails("1 2", "sobra `2` después de la expresión");
	fails(")", "token inesperado `)`");
	fails("foo", "identificador desconocido `foo`");
	fails("\"x\"", "literal de cadena `\"x\"`");
	diag("&&, || y ?: no evalúan el operando que C no evalúa (C23 6.5.13, 6.5.14, 6.5.15)");
	val("0 && ( 1 / 0 )", 0, 4, false);
	val("0 && 1 << 40", 0, 4, false);
	val("1 || 1 / 0", 1, 4, false);
	val("1 || ( 1 % 0 )", 1, 4, false);
	val("1 ? 2 : 1 / 0", 2, 4, false);
	val("0 ? 1 / 0 : 3", 3, 4, false);
	val("0 ? 1 << 99 : 3UL", 3, 8, true); /* el tipo sale de las dos ramas, aunque una no se evalúe */
	val("0 && ( 0 || 1 / 0 )", 0, 4, false);
	val("1 ? 1 : 0 && 1 / 0", 1, 4, false);
	fails("1 && ( 1 / 0 )", "división por cero en `/`");
	fails("0 || 1 / 0", "división por cero en `/`");
	fails("0 ? 1 : 1 / 0", "división por cero en `/`");
	fails("1 ? 1 / 0 : 0", "división por cero en `/`");
	/* Lo que no evalúa igual tiene que ser C válido. */
	fails("0 && foo", "identificador desconocido `foo`");
	fails("0 && 08", "dígito inválido en el literal `08`");
}

static void tipos(void)
{
	diag("sizeof y casts, con el resolvedor de tipos");
	val("sizeof ( int )", 4, 8, true);
	val("sizeof ( char )", 1, 8, true);
	val("sizeof ( unsigned short )", 2, 8, true);
	val("sizeof ( long )", 8, 8, true);
	val("sizeof ( long long )", 8, 8, true);
	val("sizeof ( signed )", 4, 8, true);
	val("sizeof ( _Bool )", 1, 8, true);
	val("sizeof ( void )", 1, 8, true); /* extensión de GNU, como el kernel */
	val("sizeof ( void * )", 8, 8, true);
	val("sizeof ( const char * const )", 8, 8, true);
	val("sizeof ( u8 )", 1, 8, true);
	val("sizeof ( u64 )", 8, 8, true);
	val("sizeof ( struct x )", 16, 8, true);
	val("sizeof ( union x )", 16, 8, true);
	val("sizeof ( xs_t )", 16, 8, true);
	val("sizeof ( anon_t )", 12, 8, true);
	val("sizeof ( arr_t )", 32, 8, true);
	val("sizeof ( char [ 3 ] )", 3, 8, true);
	val("sizeof ( struct x [ 4 ] )", 64, 8, true);
	val("sizeof ( int [ 2 ] [ 3 ] )", 24, 8, true);
	val("sizeof ( u8 [ 0x7fffffff ] )", 0x7fffffff, 8, true);
	val("sizeof ( int ) * 2", 8, 8, true);
	val("( u8 ) 0x1ff", 0xff, 1, true);
	val("( s32 ) 0xffffffff", (uint64_t)-1, 4, false);
	val("( u64 ) - 1", UINT64_MAX, 8, true);
	val("( bool_t ) 0x100", 1, 1, true); /* un typedef de _Bool también da 0 o 1 */
	val("( bool_t ) 0", 0, 1, true);
	val("sizeof ( _Bool [ 3 ] )", 3, 8, true);
	fails("sizeof ( 1 )", "sizeof de una expresión (`1`) no está soportado");
	fails("sizeof ( foo )", "sizeof de una expresión (`foo`) no está soportado");
	fails("sizeof ( struct nope )", "`struct nope` no tiene definición en el TU");
	fails("sizeof ( struct )", "`struct` sin nombre");
	fails("sizeof ( struct inc )", "clang no puede calcular el tamaño de `struct inc`");
	fails("sizeof ( inc_t )", "clang no puede calcular el tamaño de `inc_t`");
	fails("sizeof ( fp_t )", "tipo `fp_t` no soportado");
	fails("sizeof ( char [ 0 ] )", "la cantidad del arreglo no es una constante positiva");
	fails("sizeof ( char [ - 1 ] )", "la cantidad del arreglo no es una constante positiva");
	fails("sizeof ( char [ 2 )", "se esperaba `]` y está `)`");
	fails("( struct x ) 1", "cast a un tipo que no es entero");
	fails("( xs_t ) 1", "cast a un tipo que no es entero");
	fails("( void ) 1", "cast a un tipo que no es entero");
	fails("( int * ) 0", "cast a un tipo que no es entero");
	/* El tamaño de un arreglo no puede dar la vuelta (clang: "array is too large"). */
	fails("sizeof ( struct big [ 4096 ] )", "el arreglo `[4096]` es demasiado grande");
	fails("sizeof ( u8 [ 0x80000000 ] )", "el arreglo `[2147483648]` es demasiado grande");
	fails("sizeof ( char [ 0x100000001 ] )", "el arreglo `[4294967297]` es demasiado grande");
	fails("sizeof ( int [ 0x40000000 ] )", "el arreglo `[1073741824]` es demasiado grande");
	/* Un arreglo de void no existe ni en GNU C (clang: "array has incomplete element type 'void'"). */
	fails("sizeof ( void [ 2 ] )", "arreglo de `void`");
}

static void expansion(void)
{
	diag("expansión de macros, como texto");
	static const mdef_t D[] = {
		{ .name = "ONE", .body = "1" },
		{ .name = "SUM", .body = "1 + 2" },
		{ .name = "REC", .body = "REC + 1" },
		{ .name = "S", .body = "\"x\"" },
		{ .name = "F", .params = "x", .body = "( x ) * 2" },
		{ .name = "ID", .params = "a", .body = "a" },
		{ .name = "G", .params = "x y", .body = "x + y" },
		{ .name = "Z", .params = "", .body = "7" },
		{ .name = "T", .params = "a b", .body = "a + b" },
		{ .name = "H", .params = "x", .body = "# x" },
		{ .name = "HH", .params = "x", .body = "x ## 1" },
		{ .name = "V", .params = "", .body = "1", .variadic = true },
		{ .name = "NOPE", .body = "1", .unavailable = true },
		{ .name = "TWICE", .params = "x", .body = "F ( x ) + F ( x )" },
		{ .name = "PARAM", .body = "n + 1" },
		{ .name = "BR", .params = "a", .body = "< a >" },
		{ .name = "MANY", .params = "a b c d e f g h i j k l m n o p q", .body = "1" },
		{ .name = "ALIAS", .body = "F" },
		{ .name = "EMPTY", .body = "" },
	};
	mtab_t t;
	mtab_init(&t, D, sizeof D / sizeof *D);
	g_macros = &t.iface;
	val("ONE", 1, 4, false);
	val("SUM * 3", 7, 4, false); /* como el preprocesador: 1 + 2 * 3 */
	val("F ( 3 )", 6, 4, false);
	val("F ( 1 + 2 )", 6, 4, false);
	val("F ( ONE )", 2, 4, false);
	val("G ( 1 , 2 )", 3, 4, false);
	val("ID ( G ( 1 , 2 ) )", 3, 4, false); /* la coma de adentro no separa argumentos de ID */
	val("Z ( )", 7, 4, false);
	val("TWICE ( 2 )", 8, 4, false);
	val("ONE EMPTY", 1, 4, false);
	/* Limitación conocida: el preprocesador re-escanea `F ( 5 )` después de reemplazar ALIAS; el evaluador
	 * expande el cuerpo solo, así que F queda sin expandir y la macro se saltea con el motivo (no da un
	 * valor equivocado). */
	fails("ALIAS ( 5 )", "identificador desconocido `F`");
	fails("REC", "identificador desconocido `REC`"); /* #define REC REC + 1: no se vuelve a expandir */
	fails("S", "literal de cadena `\"x\"`");
	fails("F", "identificador desconocido `F`"); /* con parámetros y sin `(`: no se expande */
	fails("F + 1", "identificador desconocido `F`");
	fails("ID ( )", "argumento vacío en `ID`");
	fails("G ( 1 , )", "argumento vacío en `G`");
	fails("G ( 1 )", "`G` con 1 argumentos (esperaba 2)");
	fails("G ( 1 , 2 , 3 )", "`G` con 3 argumentos (esperaba 2)");
	fails("Z ( 1 )", "`Z` con 1 argumentos (esperaba 0)");
	fails("H ( 1 )", "la macro `H` usa `#` o `##`");
	fails("HH ( 1 )", "la macro `HH` usa `#` o `##`");
	fails("V ( 1 )", "usa la macro variádica `V`");
	fails("NOPE", "no se puede leer el cuerpo de la macro `NOPE`");
	fails("F ( 1", "paréntesis sin cerrar en la invocación de `F`");
	fails("MANY ( 1 , 2 , 3 , 4 , 5 , 6 , 7 , 8 , 9 , 10 , 11 , 12 , 13 , 14 , 15 , 16 , 17 )",
	      "`MANY` con demasiados argumentos");

	char err[CEXPR_ERR_MAX] = "";
	char *s = expand_str("BR ( a [ 1 , 2 ] )", &t.iface, err, sizeof err);
	is_str(s, "< a [ 1 , 2 ] >", "los corchetes agrupan como los paréntesis: la coma de adentro no separa");
	free(s);
	s = expand_str("BR ( ( 1 , 2 ) )", &t.iface, err, sizeof err);
	is_str(s, "< ( 1 , 2 ) >", "los paréntesis anidados agrupan");
	free(s);
	s = expand_str("F", &t.iface, err, sizeof err);
	is_str(s, "F", "una macro con parámetros sin `(` queda como está");
	free(s);
	s = expand_str("REC", &t.iface, err, sizeof err);
	is_str(s, "REC + 1", "una macro recursiva se expande una vez");
	free(s);

	/* Los parámetros de la macro que se evalúa no se sustituyen, aunque haya una macro con su nombre. */
	static const char *const P[] = { "n", "ONE" };
	cval_t v;
	ok(!eval_with("ONE + n", &t.iface, nullptr, P, 2, &v, err, sizeof err) &&
	           strcmp(err, "depende de parámetros") == 0,
	   "un parámetro de la macro no se expande aunque se llame como otra macro");
	ok(!eval_with("PARAM", &t.iface, nullptr, P, 2, &v, err, sizeof err) &&
	           strcmp(err, "depende de parámetros") == 0,
	   "adentro de una macro expandida, el parámetro sigue siendo el parámetro");
	ok(eval_with("( u8 ) 1", &t.iface, nullptr, nullptr, 0, &v, err, sizeof err) == false &&
	           strcmp(err, "identificador desconocido `u8`") == 0,
	   "sin resolvedor de tipos, un typedef no es un tipo");
	mtab_free(&t);

	diag("profundidad de la expansión: 48 niveles");
	static mdef_t chain[50];
	static char names[50][8], bodies[50][8];
	for (int i = 0; i < 50; i++) {
		(void)snprintf(names[i], sizeof names[i], "M%d", i);
		(void)snprintf(bodies[i], sizeof bodies[i], i == 49 ? "1" : "M%d", i + 1);
		chain[i] = (mdef_t){ .name = names[i], .body = bodies[i] };
	}
	mtab_init(&t, chain, 50);
	g_macros = &t.iface;
	val("M2", 1, 4, false); /* 48 niveles: M2 … M49 */
	fails("M1", "expansión demasiado profunda en `M49`");
	fails("M0", "expansión demasiado profunda en `M48`");
	mtab_free(&t);
	g_macros = nullptr;
}

static void arboles(void)
{
	diag("árboles con parámetros: copia, comparación y JSON");
	static const char *const P[] = { "n" };
	toks_t t = tk("( n << 8 ) | - n | ~ 3");
	cexpr_t c;
	cexpr_init(&c, nullptr, nullptr, P, 1);
	if (setjmp(c.jb)) {
		ok(false, "el árbol se arma: %s", c.err);
		cexpr_free(&c);
		tk_free(&t);
		return;
	}
	expr_t *e = cexpr_eval(&c, t.v, t.n);
	ok(e->k == E_BIN, "una expresión con parámetros queda como árbol");
	expr_t *d = expr_dup(e);
	ok(expr_eq(e, d), "la copia es igual al original");
	toks_t t2 = tk("( n << 8 ) | - n | ~ 4");
	expr_t *e2 = cexpr_eval(&c, t2.v, t2.n);
	ok(!expr_eq(e, e2), "otra constante no es igual");
	toks_t t3 = tk("n");
	ok(!expr_eq(e, cexpr_eval(&c, t3.v, t3.n)), "otro tipo de nodo no es igual");
	char *buf = nullptr;
	size_t len = 0;
	FILE *f = open_memstream(&buf, &len);
	json_t j;
	json_init(&j, f);
	expr_emit(&j, nullptr, d);
	(void)fclose(f);
	is_str(buf,
	       "{\n  \"op\": \"|\",\n  \"l\": {\n    \"op\": \"|\",\n    \"l\": {\n      \"op\": \"<<\",\n"
	       "      \"l\": {\n        \"param\": \"n\"\n      },\n      \"r\": {\n        \"int\": 8\n      }\n"
	       "    },\n    \"r\": {\n      \"op\": \"-\",\n      \"a\": {\n        \"param\": \"n\"\n      }\n    }\n"
	       "  },\n  \"r\": {\n    \"int\": -4\n  }\n}\n",
	       "el árbol en JSON");
	free(buf);
	expr_free(d);
	cexpr_free(&c);
	tk_free(&t);
	tk_free(&t2);
	tk_free(&t3);
}

static void valores(void)
{
	diag("cval_* directo");
	is_i64((int64_t)cval_norm(0x1ff, 1, true), 0xff, "cval_norm trunca a 1 byte sin signo");
	is_i64((int64_t)cval_norm(0x80, 1, false), -128, "cval_norm extiende el signo de 1 byte");
	is_i64((int64_t)cval_norm(0x8000, 2, false), -32768, "cval_norm extiende el signo de 2 bytes");
	is_i64((int64_t)cval_norm(UINT64_MAX, 8, false), -1, "cval_norm no toca 8 bytes");
	cval_t a = { 1, false, 1 }, b = { 1, true, 2 };
	cval_usual(&a, &b);
	ok(a.size == 4 && !a.uns && b.size == 4 && !b.uns, "char y unsigned short promueven a int");
	cval_t x = { 1, true, 4 }, y = { (uint64_t)-1, false, 8 };
	cval_usual(&x, &y);
	ok(x.size == 8 && !x.uns && y.size == 8 && !y.uns, "unsigned int y long dan long");
	cval_t u = { 1, true, 8 }, s = { (uint64_t)-1, false, 8 };
	cval_usual(&u, &s);
	ok(u.uns && s.uns && s.bits == UINT64_MAX, "unsigned long y long dan unsigned long");
	cval_t r;
	char err[64];
	ok(!cval_bin("?", (cval_t){ 1, false, 4 }, (cval_t){ 1, false, 4 }, &r, err, sizeof err) &&
	           strcmp(err, "operador desconocido `?`") == 0,
	   "cval_bin con un operador que no es de C falla");
	r = cval_un("!", (cval_t){ 0, true, 8 });
	ok(r.bits == 1 && r.size == 4 && !r.uns, "! da int");
}

int main(void)
{
	literales();
	caracteres();
	conversiones();
	precedencia();
	tipos();
	expansion();
	arboles();
	valores();
	return tap_done();
}
