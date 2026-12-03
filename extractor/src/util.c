#include "util.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void die(const char *fmt, const char *arg)
{
	(void)fprintf(stderr, "FALLA: ");
	(void)fprintf(stderr, fmt, arg);
	(void)fputc('\n', stderr);
	exit(1);
}

void dief(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	(void)fprintf(stderr, "FALLA: ");
	(void)vfprintf(stderr, fmt, ap);
	(void)fputc('\n', stderr);
	va_end(ap);
	exit(1);
}

char *xstrdup(const char *s)
{
	char *d = strdup(s ? s : "");
	if (!d)
		die("%s", "sin memoria");
	return d;
}

void *xrealloc(void *p, size_t n)
{
	void *r = realloc(p, n ? n : 1);
	if (!r)
		die("%s", "sin memoria");
	return r;
}

/* vec_ptr apunta al puntero del arreglo (void **), n y cap son sus contadores. */
void vec_push(void *vec_ptr, size_t *n, size_t *cap, size_t elem, const void *item)
{
	void **vp = vec_ptr;
	if (*n == *cap) {
		*cap = *cap ? *cap * 2 : 16;
		*vp = xrealloc(*vp, *cap * elem);
	}
	memcpy((char *)*vp + *n * elem, item, elem);
	(*n)++;
}
