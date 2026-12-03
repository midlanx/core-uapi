/* sysfind.h — las syscalls definidas en un TU (el adaptador de libclang de syscall.h).
 *
 * Cada `SYSCALL_DEFINEn(x, …)` del kernel se expande a `__do_sys_x(…)`: de ahí salen los parámetros con su
 * tipo (con `__user`), y del análisis del TU, sus flags y la clase del valor de retorno.
 */
#pragma once
#include <clang-c/Index.h>
#include <stddef.h>

#include "analysis.h"
#include "syscall.h"

/* Llena las syscalls de `sys` (las `wanted` que todavía no se encontraron) que define el TU. `src` es el
 * archivo del kernel (va al IR). Devuelve cuántas encontró, o -1 con el motivo en err. */
int sysfind_tu(CXTranslationUnit tu, const analysis_t *an, const char *root, const char *src, syscall_t *sys,
               size_t nsys, char *err, size_t n);
