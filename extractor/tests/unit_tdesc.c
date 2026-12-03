/* Los descriptores de tipo y el registro de structs (tdesc.h), armados a mano: su JSON y la búsqueda de
 * tipos excluidos. */
#include <stdlib.h>

#include "tap.h"
#include "tdesc.h"
#include "util.h"

static char *emit_type(const tdesc_t *t)
{
	char *buf = nullptr;
	size_t len = 0;
	FILE *f = open_memstream(&buf, &len);
	json_t j;
	json_init(&j, f);
	tdesc_emit(&j, nullptr, t);
	(void)fclose(f);
	return buf;
}

static bool excl(const char *tag, void *ctx)
{
	return strcmp(tag, (const char *)ctx) == 0;
}

int main(void)
{
	tdesc_t *i32 = tdesc_new(T_INT);
	i32->size = 4;
	i32->is_signed = true;
	i32->c = xstrdup("int");
	char *s = emit_type(i32);
	is_str(s, "{\n  \"kind\": \"int\",\n  \"c\": \"int\",\n  \"size\": 4,\n  \"signed\": true\n}\n", "un int");
	free(s);

	tdesc_t *v = tdesc_new(T_VOID);
	v->c = xstrdup("void");
	ok(v->size == -1, "tdesc_new deja el tamaño en -1 (no aplica)");
	tdesc_t *p = tdesc_new(T_PTR);
	p->size = 8;
	p->user = true;
	p->is_const = true;
	p->c = xstrdup("const void *");
	p->sub = v;
	s = emit_type(p);
	is_str(s,
	       "{\n  \"kind\": \"ptr\",\n  \"c\": \"const void *\",\n  \"size\": 8,\n  \"user\": true,\n"
	       "  \"const\": true,\n  \"pointee\": {\n    \"kind\": \"void\",\n    \"c\": \"void\"\n  }\n}\n",
	       "un puntero __user a const void (void sin tamaño)");
	free(s);

	tdesc_t fnp = { .kind = T_FUNC, .size = 8, .c = (char *)"int (*)(void)" };
	s = emit_type(&fnp);
	is_str(s, "{\n  \"kind\": \"funcptr\",\n  \"c\": \"int (*)(void)\",\n  \"size\": 8,\n  \"user\": false\n}\n",
	       "un puntero a función es opaco");
	free(s);
	tdesc_t fl = { .kind = T_FLOAT, .size = 8, .c = (char *)"double" };
	s = emit_type(&fl);
	is_str(s, "{\n  \"kind\": \"float\",\n  \"c\": \"double\",\n  \"size\": 8\n}\n", "un double");
	free(s);
	tdesc_t ot = { .kind = T_OTHER, .size = 16, .c = (char *)"__int128 vector" };
	s = emit_type(&ot);
	is_str(s, "{\n  \"kind\": \"other\",\n  \"c\": \"__int128 vector\",\n  \"size\": 16\n}\n", "otro tipo");
	free(s);

	/* El registro: struct s { int a; struct ex *e[2]; } y struct ex, excluida. */
	size_t si = records_add(xstrdup("c:@S@s"));
	size_t ei = records_add(xstrdup("c:@S@ex"));
	size_t ui = records_add(xstrdup("c:@U@anon@x.h:3:1"));
	ok(records_count() == 3 && records_find("c:@S@ex") == records_at(ei) && records_find("c:@S@no") == nullptr,
	   "records_add, records_find y records_at");
	record_t *ex = records_at(ei);
	*ex = (record_t){ .usr = ex->usr,
		          .tag = xstrdup("ex"),
		          .size = -1,
		          .align = -1,
		          .header = xstrdup("ex.h"),
		          .line = 9,
		          .fields = calloc(1, sizeof(field_t)) };
	record_t *u = records_at(ui);
	*u = (record_t){ .usr = u->usr,
		         .tag = xstrdup("anon_2"),
		         .is_union = true,
		         .anonymous = true,
		         .size = 4,
		         .align = 4,
		         .uapi = true,
		         .header = xstrdup("include/uapi/x.h"),
		         .line = 3,
		         .fields = calloc(1, sizeof(field_t)) };
	tdesc_t *rec = tdesc_new(T_RECORD);
	rec->size = -1;
	rec->c = xstrdup("struct ex");
	rec->record_usr = xstrdup("c:@S@ex");
	tdesc_t *pe = tdesc_new(T_PTR);
	pe->size = 8;
	pe->c = xstrdup("struct ex *");
	pe->sub = rec;
	tdesc_t *arr = tdesc_new(T_ARRAY);
	arr->size = 16;
	arr->count = 2;
	arr->c = xstrdup("struct ex *[2]");
	arr->sub = pe;
	record_t *r = records_at(si);
	*r = (record_t){ .usr = r->usr,
		         .tag = xstrdup("s"),
		         .packed = true,
		         .size = 24,
		         .align = 8,
		         .uapi = true,
		         .header = xstrdup("include/uapi/s.h"),
		         .line = 1,
		         .nfields = 3,
		         .fields = calloc(3, sizeof(field_t)) };
	r->fields[0] = (field_t){ .name = xstrdup("a"), .offset_bits = 0, .bit_width = 3, .type = i32 };
	r->fields[1] = (field_t){ .name = xstrdup("e"), .offset_bits = 64, .bit_width = -1, .type = arr };
	r->fields[2] =
		(field_t){ .name = xstrdup(""), .offset_bits = 32, .bit_width = -1, .type = tdesc_new(T_RECORD) };
	r->fields[2].type->size = 4;
	r->fields[2].type->c = xstrdup("union (anonymous)");
	r->fields[2].type->record_usr = xstrdup("c:@U@anon@x.h:3:1");

	char msg[512];
	ok(records_find_excluded(excl, (void *)"ex", msg, sizeof msg) &&
	           strcmp(msg, "el tipo emitido `s` tiene el campo `e` de tipo excluido `ex` (ex.h:9)") == 0,
	   "un campo (a través de un arreglo de punteros) de un tipo excluido falla, con el camino");
	ok(!records_find_excluded(excl, (void *)"otro", msg, sizeof msg), "sin tipos excluidos, nada");
	ok(!records_find_excluded(excl, (void *)"anon_2", msg, sizeof msg), "los anónimos no se excluyen por tag");
	ok(records_find_excluded(excl, (void *)"s", msg, sizeof msg) &&
	           strcmp(msg, "el tipo excluido `s` (include/uapi/s.h:1) es alcanzable desde una syscall emitida") ==
	                   0,
	   "un tipo excluido al que no llega ningún campo: lo alcanzó una syscall");

	s = emit_type(arr);
	is_str(s,
	       "{\n  \"kind\": \"array\",\n  \"c\": \"struct ex *[2]\",\n  \"size\": 16,\n  \"count\": 2,\n"
	       "  \"elem\": {\n    \"kind\": \"ptr\",\n    \"c\": \"struct ex *\",\n    \"size\": 8,\n"
	       "    \"user\": false,\n    \"const\": false,\n    \"pointee\": {\n      \"kind\": \"record\",\n"
	       "      \"c\": \"struct ex\",\n      \"tag\": \"ex\",\n      \"union\": false\n    }\n  }\n}\n",
	       "un arreglo de punteros a struct: el tag sale del registro");
	free(s);
	tdesc_t lost = { .kind = T_RECORD, .size = 4, .c = (char *)"struct ?", .record_usr = (char *)"c:@S@no" };
	s = emit_type(&lost);
	ok(strstr(s, "\"tag\": \"?\"") != nullptr, "un record que no está en el registro sale con tag `?`");
	free(s);

	char *buf = nullptr;
	size_t len = 0;
	FILE *f = open_memstream(&buf, &len);
	json_t j;
	json_init(&j, f);
	json_obj_begin(&j, nullptr);
	records_emit(&j);
	json_obj_end(&j);
	(void)fclose(f);
	ok(strstr(buf,
	          "\"tag\": \"s\",\n      \"kind\": \"struct\",\n      \"anonymous\": false,\n      \"packed\": true,\n"
	          "      \"incomplete\": false,\n      \"size\": 24,\n      \"align\": 8,\n      \"uapi\": true,\n"
	          "      \"header\": \"include/uapi/s.h\",\n      \"line\": 1,\n      \"fields\": [\n        {\n"
	          "          \"name\": \"a\",\n          \"offset_bits\": 0,\n          \"bit_width\": 3,\n") !=
	           nullptr,
	   "records_emit: una struct packed con un bitfield");
	ok(strstr(buf, "\"name\": \"e\",\n          \"offset_bits\": 64,\n          \"bit_width\": null,\n") != nullptr,
	   "un campo que no es bitfield tiene bit_width null");
	ok(strstr(buf, "\"tag\": \"ex\",\n      \"kind\": \"struct\",\n      \"anonymous\": false,\n"
	               "      \"packed\": false,\n      \"incomplete\": true,\n") != nullptr,
	   "una struct sin tamaño es incompleta");
	ok(strstr(buf, "\"tag\": \"anon_2\",\n      \"kind\": \"union\",\n      \"anonymous\": true,\n") != nullptr,
	   "una union anónima");
	free(buf);
	free(p->c);
	free(p);
	free(v->c);
	free(v);
	return tap_done();
}
