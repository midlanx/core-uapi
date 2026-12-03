#include "json.h"

#include <stdarg.h>

/* Cada escritura se mira: la primera que falla deja el escritor fallado (json_ok). */
static void put(json_t *j, const char *s)
{
	if (!j->err && fputs(s, j->f) == EOF)
		j->err = "no se pudo escribir el JSON";
}

static void putch(json_t *j, char c)
{
	if (!j->err && fputc(c, j->f) == EOF)
		j->err = "no se pudo escribir el JSON";
}

[[gnu::format(printf, 2, 3)]] static void putf(json_t *j, const char *fmt, ...);

static void indent(json_t *j)
{
	for (int i = 0; i < j->depth; i++)
		put(j, "  ");
}

static void escaped(json_t *j, const char *s)
{
	putch(j, '"');
	for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
		switch (*p) {
		case '"':
			put(j, "\\\"");
			break;
		case '\\':
			put(j, "\\\\");
			break;
		case '\n':
			put(j, "\\n");
			break;
		case '\t':
			put(j, "\\t");
			break;
		default:
			if (*p < 0x20)
				putf(j, "\\u%04x", *p);
			else
				putch(j, (char)*p);
		}
	}
	putch(j, '"');
}

static void member(json_t *j, const char *key)
{
	if (j->depth > 0) {
		if (!j->first[j->depth])
			putch(j, ',');
		j->first[j->depth] = false;
		putch(j, '\n');
		indent(j);
	}
	if (key) {
		escaped(j, key);
		put(j, ": ");
	}
}

/* Más de JSON_MAX_DEPTH niveles: el escritor queda fallado y no escribe nada más (json_ok). */
static void open_scope(json_t *j, char c)
{
	if (j->depth + 1 >= JSON_MAX_DEPTH) {
		j->err = "JSON demasiado anidado";
		return;
	}
	putch(j, c);
	j->first[++j->depth] = true;
}

static void close_scope(json_t *j, char c)
{
	bool empty = j->first[j->depth];
	j->depth--;
	if (!empty) {
		putch(j, '\n');
		indent(j);
	}
	putch(j, c);
	if (j->depth == 0)
		putch(j, '\n');
}

void json_init(json_t *j, FILE *f)
{
	*j = (json_t){ .f = f };
}

void json_obj_begin(json_t *j, const char *key)
{
	if (j->err)
		return;
	member(j, key);
	open_scope(j, '{');
}

void json_obj_end(json_t *j)
{
	if (j->err)
		return;
	close_scope(j, '}');
}

void json_arr_begin(json_t *j, const char *key)
{
	if (j->err)
		return;
	member(j, key);
	open_scope(j, '[');
}

void json_arr_end(json_t *j)
{
	if (j->err)
		return;
	close_scope(j, ']');
}

void json_str(json_t *j, const char *key, const char *val)
{
	if (j->err)
		return;
	member(j, key);
	escaped(j, val ? val : "");
}

void json_int(json_t *j, const char *key, long long val)
{
	if (j->err)
		return;
	member(j, key);
	putf(j, "%lld", val);
}

void json_uint(json_t *j, const char *key, unsigned long long val)
{
	if (j->err)
		return;
	member(j, key);
	putf(j, "%llu", val);
}

void json_bool(json_t *j, const char *key, bool val)
{
	if (j->err)
		return;
	member(j, key);
	put(j, val ? "true" : "false");
}

void json_null(json_t *j, const char *key)
{
	if (j->err)
		return;
	member(j, key);
	put(j, "null");
}

bool json_ok(const json_t *j)
{
	return !j->err;
}

const char *json_error(const json_t *j)
{
	return j->err;
}

static void putf(json_t *j, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	if (!j->err && vfprintf(j->f, fmt, ap) < 0)
		j->err = "no se pudo escribir el JSON";
	va_end(ap);
}
