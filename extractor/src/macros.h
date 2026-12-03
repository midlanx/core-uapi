/* macros.h — constantes, ioctls y structs de los headers del manifiesto (el adaptador de libclang).
 *
 * Por cada translation unit (`src` o `tu`) se juntan TODAS las definiciones de macro, los
 * typedefs y los tags; se emiten sólo las macros que viven en los headers del manifiesto.
 * Las expresiones las evalúa cexpr.h, un evaluador propio de enteros de C (sobre los tokens): la
 * comparación posterior con clang tiene que ser independiente de él. Este módulo le da las macros y los
 * tipos del TU por sus dos interfaces; qué es constante, ioctl o salteada lo decide defs.h.
 */
#pragma once
#include <clang-c/Index.h>

#include "cexpr.h"
#include "json.h"
#include "manifest.h"

void macros_init(const manifest_t *m, const char *kernel_root);
/* label: el archivo del kernel que se parseó (para los mensajes de falla). */
void macros_scan_tu(CXTranslationUnit tu, const char *label);
/* Cierra la extracción: headers que ningún TU vio, tipos excluidos alcanzables. Falla. */
void macros_finish(void);

size_t macros_n_constants(void);
size_t macros_n_ioctls(void);
size_t macros_n_skipped(void);
void macros_emit_skipped(json_t *j);   /* array "skipped_macros" */
void macros_emit_constants(json_t *j); /* array "constants" */
void macros_emit_ioctls(json_t *j);    /* array "ioctls" */

/* La tabla de macros y el resolvedor de tipos de un TU, sin procesar sus macros (lo que hace
 * macros_scan_tu entre medio). Valen hasta macros_tu_free. Pide macros_init antes. */
void macros_tu_load(CXTranslationUnit tu, const char *label);
const cmacros_t *macros_tu_macros(void);
const ctypes_t *macros_tu_types(void);
void macros_tu_free(void);
