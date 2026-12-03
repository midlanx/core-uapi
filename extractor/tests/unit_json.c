/* El escritor JSON (json.h), sobre open_memstream: escapes, vacíos, comas, anidamiento y el límite. */
#include <stdlib.h>

#include "json.h"
#include "tap.h"

typedef struct {
	char *buf;
	size_t len;
	FILE *f;
	json_t j;
} out_t;

static void open_out(out_t *o)
{
	o->buf = nullptr;
	o->f = open_memstream(&o->buf, &o->len);
	json_init(&o->j, o->f);
}

static void close_out(out_t *o)
{
	(void)fclose(o->f);
}

int main(void)
{
	out_t o;
	open_out(&o);
	json_obj_begin(&o.j, nullptr);
	json_str(&o.j, "s", "comillas \" barra \\ nueva\nlínea tab\t ctrl\x01 del\x7f ñ");
	json_str(&o.j, "nulo", nullptr);
	json_int(&o.j, "i", -9223372036854775807LL - 1);
	json_uint(&o.j, "u", 18446744073709551615ULL);
	json_bool(&o.j, "t", true);
	json_bool(&o.j, "f", false);
	json_null(&o.j, "n");
	json_obj_begin(&o.j, "vacío");
	json_obj_end(&o.j);
	json_arr_begin(&o.j, "a");
	json_int(&o.j, nullptr, 1);
	json_arr_begin(&o.j, nullptr);
	json_arr_end(&o.j);
	json_obj_begin(&o.j, nullptr);
	json_str(&o.j, "k\"", "v");
	json_obj_end(&o.j);
	json_arr_end(&o.j);
	json_obj_end(&o.j);
	close_out(&o);
	is_str(o.buf,
	       "{\n"
	       "  \"s\": \"comillas \\\" barra \\\\ nueva\\nlínea tab\\t ctrl\\u0001 del\x7f ñ\",\n"
	       "  \"nulo\": \"\",\n"
	       "  \"i\": -9223372036854775808,\n"
	       "  \"u\": 18446744073709551615,\n"
	       "  \"t\": true,\n"
	       "  \"f\": false,\n"
	       "  \"n\": null,\n"
	       "  \"vacío\": {},\n"
	       "  \"a\": [\n"
	       "    1,\n"
	       "    [],\n"
	       "    {\n"
	       "      \"k\\\"\": \"v\"\n"
	       "    }\n"
	       "  ]\n"
	       "}\n",
	       "escapes, enteros en los extremos, vacíos, comas e indentación");
	ok(json_ok(&o.j), "json_ok sin anidar de más");
	free(o.buf);

	open_out(&o);
	json_arr_begin(&o.j, nullptr);
	json_arr_end(&o.j);
	close_out(&o);
	is_str(o.buf, "[]\n", "un array vacío arriba de todo");
	free(o.buf);

	diag("el límite: JSON_MAX_DEPTH niveles");
	open_out(&o);
	for (int i = 0; i < JSON_MAX_DEPTH - 1; i++)
		json_arr_begin(&o.j, nullptr);
	ok(json_ok(&o.j), "63 niveles entran");
	for (int i = 0; i < JSON_MAX_DEPTH - 1; i++)
		json_arr_end(&o.j);
	close_out(&o);
	int open = 0, closed = 0;
	for (size_t i = 0; i < o.len; i++) {
		open += o.buf[i] == '[';
		closed += o.buf[i] == ']';
	}
	ok(json_ok(&o.j) && open == JSON_MAX_DEPTH - 1 && closed == open && strcmp(o.buf + o.len - 2, "]\n") == 0,
	   "y se cierran todos");
	free(o.buf);

	open_out(&o);
	for (int i = 0; i < JSON_MAX_DEPTH; i++)
		json_obj_begin(&o.j, i ? "k" : nullptr);
	ok(!json_ok(&o.j) && strcmp(json_error(&o.j), "JSON demasiado anidado") == 0,
	   "64 niveles fallan: json_ok da false, con el motivo");
	size_t len = (fflush(o.f), o.len);
	json_str(&o.j, "x", "y");
	json_int(&o.j, "x", 1);
	json_uint(&o.j, "x", 1);
	json_bool(&o.j, "x", true);
	json_null(&o.j, "x");
	json_arr_begin(&o.j, "x");
	json_arr_end(&o.j);
	json_obj_end(&o.j);
	(void)fflush(o.f);
	ok(o.len == len, "después de fallar no escribe nada más");
	close_out(&o);
	free(o.buf);

	diag("un error de escritura también deja el escritor fallado");
	char small[8];
	FILE *f = fmemopen(small, sizeof small, "w");
	(void)setvbuf(f, nullptr, _IONBF, 0);
	json_t j;
	json_init(&j, f);
	ok(json_ok(&j) && json_error(&j) == nullptr, "al empezar no hay error");
	json_obj_begin(&j, nullptr);
	json_str(&j, "una clave larga", "que no entra en 8 bytes");
	ok(!json_ok(&j) && strcmp(json_error(&j), "no se pudo escribir el JSON") == 0,
	   "lo que no se pudo escribir se ve en json_ok, con el motivo");
	(void)fclose(f);
	return tap_done();
}
