/* tdesc.h — descriptores de tipo propios del IR, y el registro de structs y unions.
 *
 * Los CXType de libclang mueren con su translation unit; el IR junta información de
 * varios archivos del kernel, así que los tipos se copian a esta forma propia. Esta parte no conoce
 * libclang: la llena el adaptador (types.c), y la emiten el extractor del kernel y el de Vulkan.
 */
#pragma once
#include <stddef.h>

#include "json.h"

typedef enum {
	T_VOID,
	T_INT, /* enteros, char, bool, enums */
	T_FLOAT,
	T_PTR,
	T_ARRAY,  /* count >= 0; count == -1 es array flexible */
	T_RECORD, /* struct o union, ver record_usr */
	T_FUNC,   /* puntero a función: opaco en el IR */
	T_OTHER,
} tkind_t;

typedef struct tdesc tdesc_t;
struct tdesc {
	tkind_t kind;
	long long size;   /* bytes; -1 si no aplica */
	bool is_signed;   /* T_INT */
	bool is_const;    /* el tipo apuntado/elemento es const (T_PTR) */
	bool user;        /* T_PTR: __user (btf_type_tag("user")) */
	char *c;          /* tipo C canónico, para lectura humana */
	char *record_usr; /* T_RECORD: USR de la declaración */
	long long count;  /* T_ARRAY */
	tdesc_t *sub;     /* T_PTR: apuntado · T_ARRAY: elemento */
};

typedef struct {
	char *name; /* "" si es un miembro anónimo */
	long long offset_bits;
	int bit_width; /* -1 si no es bitfield */
	tdesc_t *type;
} field_t;

typedef struct {
	char *usr;
	char *tag; /* nombre del tag, o sintetizado si es anónimo */
	bool is_union;
	bool anonymous;
	bool packed; /* __attribute__((packed)) */
	long long size, align;
	bool uapi;    /* declarado bajo un directorio uapi/ del kernel */
	char *header; /* ruta relativa al árbol del kernel */
	unsigned line;
	size_t nfields;
	field_t *fields;
} record_t;

tdesc_t *tdesc_new(tkind_t k);
void tdesc_emit(json_t *j, const char *key, const tdesc_t *t);

/* El registro de structs y unions alcanzadas, por clave (el USR, con la ubicación si es anónima). */
record_t *records_find(const char *usr);
/* Agrega un record vacío con esa clave (pasa a ser del registro) y devuelve su índice. El puntero de
 * records_at deja de valer cuando se agrega otro. */
size_t records_add(char *usr);
record_t *records_at(size_t i);
size_t records_count(void);
void records_emit(json_t *j);
/* Devuelve true si algún tipo registrado está excluido (por su tag); msg dice cuál y desde dónde
 * se llegó a él. */
bool records_find_excluded(bool (*excluded)(const char *tag, void *ctx), void *ctx, char *msg, size_t n);
