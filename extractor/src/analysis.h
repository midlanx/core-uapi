/* analysis.h — semántica de recursos extraída de los CUERPOS de las funciones (el adaptador de libclang).
 *
 * Recorre cada función definida en el TU y arma el modelo de an_model.h (llamadas, casts a puntero y de
 * dónde salen los retornos); la tabla de sumideros y la propagación hasta el punto fijo están allá.
 */
#pragma once
#include <clang-c/Index.h>
#include <stddef.h>

#include "an_model.h"

typedef struct analysis analysis_t;

/* Analiza todo el TU. Devuelve nullptr si falla (con el motivo en stderr). */
analysis_t *analysis_run(CXTranslationUnit tu);
/* Resumen de una función definida en el TU, o nullptr. */
const summary_t *analysis_summary(const analysis_t *a, const char *fn);
size_t analysis_functions(const analysis_t *a);
int analysis_iterations(const analysis_t *a);
void analysis_free(analysis_t *a);
