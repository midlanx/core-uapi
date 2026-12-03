#include "tdesc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

static record_t *g_records;
static size_t g_nrecords, g_caprecords;

tdesc_t *tdesc_new(tkind_t k)
{
	tdesc_t *t = calloc(1, sizeof *t);
	if (!t)
		die("%s", "sin memoria");
	t->kind = k;
	t->size = -1;
	return t;
}

record_t *records_find(const char *usr)
{
	for (size_t i = 0; i < g_nrecords; i++)
		if (strcmp(g_records[i].usr, usr) == 0)
			return &g_records[i];
	return nullptr;
}

size_t records_add(char *usr)
{
	record_t r = { .usr = usr };
	vec_push(&g_records, &g_nrecords, &g_caprecords, sizeof r, &r);
	return g_nrecords - 1;
}

record_t *records_at(size_t i)
{
	return &g_records[i];
}

static const tdesc_t *strip_to_record(const tdesc_t *t)
{
	while (t && (t->kind == T_PTR || t->kind == T_ARRAY))
		t = t->sub;
	return t && t->kind == T_RECORD ? t : nullptr;
}

bool records_find_excluded(bool (*excluded)(const char *tag, void *ctx), void *ctx, char *msg, size_t n)
{
	for (size_t i = 0; i < g_nrecords; i++) {
		const record_t *r = &g_records[i];
		if (r->anonymous || !excluded(r->tag, ctx))
			continue;
		for (size_t k = 0; k < g_nrecords; k++)
			for (size_t f = 0; f < g_records[k].nfields; f++) {
				const tdesc_t *t = strip_to_record(g_records[k].fields[f].type);
				if (t && strcmp(t->record_usr, r->usr) == 0) {
					(void)snprintf(msg, n,
					               "el tipo emitido `%s` tiene el campo `%s` de tipo excluido `%s` "
					               "(%s:%u)",
					               g_records[k].tag, g_records[k].fields[f].name, r->tag, r->header,
					               r->line);
					return true;
				}
			}
		(void)snprintf(msg, n, "el tipo excluido `%s` (%s:%u) es alcanzable desde una syscall emitida", r->tag,
		               r->header, r->line);
		return true;
	}
	return false;
}

static const char *kind_name(tkind_t k)
{
	switch (k) {
	case T_VOID:
		return "void";
	case T_INT:
		return "int";
	case T_FLOAT:
		return "float";
	case T_PTR:
		return "ptr";
	case T_ARRAY:
		return "array";
	case T_RECORD:
		return "record";
	case T_FUNC:
		return "funcptr";
	default:
		return "other";
	}
}

void tdesc_emit(json_t *j, const char *key, const tdesc_t *t)
{
	json_obj_begin(j, key);
	json_str(j, "kind", kind_name(t->kind));
	json_str(j, "c", t->c);
	if (t->size >= 0)
		json_int(j, "size", t->size);
	switch (t->kind) {
	case T_INT:
		json_bool(j, "signed", t->is_signed);
		break;
	case T_PTR:
		json_bool(j, "user", t->user);
		json_bool(j, "const", t->is_const);
		tdesc_emit(j, "pointee", t->sub);
		break;
	case T_FUNC:
		json_bool(j, "user", t->user);
		break;
	case T_ARRAY:
		json_int(j, "count", t->count);
		tdesc_emit(j, "elem", t->sub);
		break;
	case T_RECORD: {
		record_t *r = records_find(t->record_usr);
		json_str(j, "tag", r ? r->tag : "?");
		json_bool(j, "union", r && r->is_union);
		break;
	}
	default:
		break;
	}
	json_obj_end(j);
}

size_t records_count(void)
{
	return g_nrecords;
}

void records_emit(json_t *j)
{
	json_arr_begin(j, "types");
	for (size_t i = 0; i < g_nrecords; i++) {
		record_t *r = &g_records[i];
		json_obj_begin(j, nullptr);
		json_str(j, "tag", r->tag);
		json_str(j, "kind", r->is_union ? "union" : "struct");
		json_bool(j, "anonymous", r->anonymous);
		json_bool(j, "packed", r->packed);
		/* size < 0: libclang no puede calcular el layout (tipo incompleto: solo hay una
		 * declaración adelantada). Solo se puede usar detrás de un puntero. */
		json_bool(j, "incomplete", r->size < 0);
		json_int(j, "size", r->size);
		json_int(j, "align", r->align);
		json_bool(j, "uapi", r->uapi);
		json_str(j, "header", r->header);
		json_int(j, "line", r->line);
		json_arr_begin(j, "fields");
		for (size_t k = 0; k < r->nfields; k++) {
			field_t *f = &r->fields[k];
			json_obj_begin(j, nullptr);
			json_str(j, "name", f->name);
			json_int(j, "offset_bits", f->offset_bits);
			if (f->bit_width >= 0)
				json_int(j, "bit_width", f->bit_width);
			else
				json_null(j, "bit_width");
			tdesc_emit(j, "type", f->type);
			json_obj_end(j);
		}
		json_arr_end(j);
		json_obj_end(j);
	}
	json_arr_end(j);
}
