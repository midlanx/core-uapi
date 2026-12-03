/* util.h — fallas y memoria: "fallar ruidoso", nunca emitir menos en silencio. */
#pragma once
#include <stddef.h>

[[noreturn]] void die(const char *fmt, const char *arg);
[[noreturn]] void dief(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
char *xstrdup(const char *s);
void *xrealloc(void *p, size_t n);
/* Vector de punteros que crece; el contenido lo maneja el que llama. */
void vec_push(void *vec_ptr, size_t *n, size_t *cap, size_t elem, const void *item);
