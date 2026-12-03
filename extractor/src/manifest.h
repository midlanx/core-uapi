/* manifest.h — lector del manifiesto (manifest/).
 * Una directiva por línea, `clave valor`; `#` comenta. Ver la cabecera del manifiesto. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

typedef struct {
	char **v;
	size_t n, cap;
} strvec_t;

typedef struct {
	strvec_t src, syscall, tu, header, exclude;
	/* Modo Vulkan (midland-vk-extract): headers y nombres que pide un manifiesto de Vulkan. */
	strvec_t vk_header, vk_struct, vk_typedef, vk_const, vk_pfn, vk_global_fn, vk_instance_fn, vk_device_fn;
} manifest_t;

/* Falla (y termina el programa) si no se puede leer, si hay una clave desconocida o si falta un valor. */
void manifest_load(manifest_t *m, const char *path);
/* Lo mismo sobre un FILE ya abierto, sin terminar: false con el mensaje en err. Si falla, *m queda con lo
 * leído hasta ahí (se libera con manifest_free). */
bool manifest_parse(manifest_t *m, FILE *f, const char *path, char *err, size_t n);
/* Una línea del manifiesto (se modifica). `path` y `lineno` son para el mensaje. */
bool manifest_line(manifest_t *m, char *line, const char *path, unsigned lineno, char *err, size_t n);
/* fnmatch contra los patrones `exclude`. */
bool manifest_excluded(const manifest_t *m, const char *name);
/* Índice del header (ruta relativa al kernel) en la lista `header`, o -1. */
int manifest_header_index(const manifest_t *m, const char *rel);
void manifest_free(manifest_t *m);
