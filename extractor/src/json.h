/* json.h — escritor JSON mínimo. Solo EMITE: el extractor no parsea JSON ni C. */
#pragma once
#include <stdio.h>

#define JSON_MAX_DEPTH 64

typedef struct {
	FILE *f;
	int depth;
	bool first[JSON_MAX_DEPTH];
	const char *err; /* la primera falla (ver json_error); después no se escribe nada más */
} json_t;

void json_init(json_t *j, FILE *f);
/* key es nullptr cuando el valor va dentro de un array. */
void json_obj_begin(json_t *j, const char *key);
void json_obj_end(json_t *j);
void json_arr_begin(json_t *j, const char *key);
void json_arr_end(json_t *j);
void json_str(json_t *j, const char *key, const char *val);
void json_int(json_t *j, const char *key, long long val);
void json_uint(json_t *j, const char *key, unsigned long long val);
void json_bool(json_t *j, const char *key, bool val);
void json_null(json_t *j, const char *key);
/* false si algo falló: un objeto o array de más de JSON_MAX_DEPTH niveles, o una escritura. Lo escrito
 * está incompleto y no sirve. El que escribe lo pregunta al terminar. */
bool json_ok(const json_t *j);
/* El motivo de la falla, o nullptr. */
const char *json_error(const json_t *j);
