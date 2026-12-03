/* types.h — el adaptador de libclang de los descriptores de tipo (tdesc.h): CXType → tdesc_t.
 *
 * Todo tamaño, offset y alineación viene de libclang: lo calculó el compilador.
 */
#pragma once
#include <clang-c/Index.h>
#include <stddef.h>

#include "tdesc.h"

/* Convierte un CXType (con su azúcar, para no perder __user) a tdesc_t.
 * Registra cada struct/union alcanzada. kernel_root se usa para relativizar rutas. */
tdesc_t *tdesc_from(CXType t, const char *kernel_root);

/* Registra la definición de una struct/union (por ejemplo, de un header del manifiesto). */
void records_add_decl(CXCursor decl, const char *kernel_root);
