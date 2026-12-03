/* defs.h — constantes e ioctls de los headers del manifiesto, desde las macros y los enumeradores.
 *
 * Cada macro de un header del manifiesto termina en una de tres cosas: una constante (se evalúa con
 * cexpr), un ioctl (el cuerpo es una invocación de _IO/_IOR/_IOW/_IOWR/_IOC, directa o por un envoltorio
 * como DRM_IOWR) o una macro salteada, con el motivo en el IR. Lo mismo visto desde varios TUs se emite una
 * vez; si dos TUs ven valores distintos, falla.
 *
 * No conoce libclang: las macros y los tipos entran por las interfaces de cexpr.h.
 */
#pragma once
#include <stddef.h>

#include "cexpr.h"
#include "json.h"

typedef struct defs defs_t;

/* headers: los `header` del manifiesto, por índice (los mensajes y el IR los nombran). Tienen que vivir
 * tanto como defs_t, igual que las etiquetas de TU que se pasan abajo. */
defs_t *defs_new(const char *const *headers);
void defs_free(defs_t *d);

/* Una macro del header `hdr` (línea `line`), vista en el TU `tu`. Devuelve false sólo si choca con lo que
 * se vio antes (la misma macro con otro valor u otra definición), con el mensaje en err. */
bool defs_macro(defs_t *d, const cmacro_t *m, int hdr, unsigned line, const char *tu, const cmacros_t *macros,
                const ctypes_t *types, char *err, size_t n);
/* Un enumerador de un header del manifiesto: una constante con el valor y el tipo que da el enum. */
bool defs_enum(defs_t *d, const char *name, int hdr, unsigned line, const char *tu, cval_t v, char *err, size_t n);
/* Cierra la extracción: lo que un TU no pudo evaluar pero otro sí, no queda como salteado. */
void defs_finish(defs_t *d);

size_t defs_n_constants(const defs_t *d);
size_t defs_n_ioctls(const defs_t *d);
size_t defs_n_skipped(const defs_t *d);
void defs_emit_skipped(const defs_t *d, json_t *j);   /* array "skipped_macros" */
void defs_emit_constants(const defs_t *d, json_t *j); /* array "constants" */
void defs_emit_ioctls(const defs_t *d, json_t *j);    /* array "ioctls" */
