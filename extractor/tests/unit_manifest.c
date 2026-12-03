/* El manifiesto (manifest.h): cada directiva, cada falla y los patrones `exclude`. Las líneas se arman en
 * la prueba; el lector entero corre sobre un FILE en memoria (fmemopen), sin archivos. */
#include <stdlib.h>

#include "manifest.h"
#include "tap.h"

/* Lee `text` como un manifiesto. */
static bool parse(manifest_t *m, const char *text, char *err, size_t n)
{
	FILE *f = fmemopen((void *)text, strlen(text), "r");
	bool r = manifest_parse(m, f, "m.manifest", err, n);
	(void)fclose(f);
	return r;
}

static void falla(const char *text, const char *why, const char *name)
{
	manifest_t m;
	char err[2048] = "";
	bool r = parse(&m, text, err, sizeof err);
	if (!ok(!r && strcmp(err, why) == 0, "%s", name))
		diag("  obtuvo: %s", r ? "(no falló)" : err);
	manifest_free(&m);
}

int main(void)
{
	manifest_t m;
	char err[2048] = "";
	ok(parse(&m,
	         "# comentario\n"
	         "\n"
	         "src fs/open.c          # con comentario al final\n"
	         "  syscall open*\t\n"
	         "syscall close\n"
	         "tu drivers/gpu/drm/drm_ioctl.c\n"
	         "header include/uapi/drm/drm.h\n"
	         "exclude DRM_IOCTL_*\n"
	         "vk_struct VkExtent2D\n"
	         "src fs/read_write.c",
	         err, sizeof err),
	   "un manifiesto válido (comentarios, líneas vacías, espacios, sin \\n al final)");
	ok(m.src.n == 2 && strcmp(m.src.v[0], "fs/open.c") == 0 && strcmp(m.src.v[1], "fs/read_write.c") == 0,
	   "src: los dos, en orden");
	ok(m.syscall.n == 2 && strcmp(m.syscall.v[0], "open*") == 0, "syscall");
	ok(m.tu.n == 1 && m.header.n == 1 && m.exclude.n == 1 && m.vk_struct.n == 1, "tu, header, exclude y vk_struct");
	ok(manifest_excluded(&m, "DRM_IOCTL_VERSION"), "exclude es un patrón de fnmatch");
	ok(!manifest_excluded(&m, "DRM_MODE_X"), "lo que no matchea no está excluido");
	is_i64(manifest_header_index(&m, "include/uapi/drm/drm.h"), 0, "el índice de un header del manifiesto");
	is_i64(manifest_header_index(&m, "include/uapi/drm/drm_mode.h"), -1, "un header que no está");
	manifest_free(&m);

	static const char *const VK[] = { "vk_header", "vk_struct",    "vk_typedef",     "vk_const",
		                          "vk_pfn",    "vk_global_fn", "vk_instance_fn", "vk_device_fn" };
	char text[256];
	for (size_t i = 0; i < sizeof VK / sizeof *VK; i++) {
		(void)snprintf(text, sizeof text, "vk_header a.h\n%s X\n", VK[i]);
		bool r = parse(&m, text, err, sizeof err);
		ok(r, "un manifiesto de Vulkan con `%s` no pide src ni syscall", VK[i]);
		manifest_free(&m);
	}

	diag("las fallas, con el archivo y la línea");
	falla("src fs/open.c\nsyscall\n", "m.manifest:2: `syscall` sin valor", "una directiva sin valor");
	falla("src fs/open.c\nsyscall   # nada\n", "m.manifest:2: `syscall` sin valor", "sin valor, con comentario");
	falla("src fs/open.c fs/stat.c\nsyscall x\n",
	      "m.manifest:1: `src` toma un solo valor, hay espacios en `fs/open.c fs/stat.c`", "dos valores");
	falla("src a.c\nsyscall x\nsrcs b.c\n", "m.manifest:3: directiva desconocida `srcs`",
	      "una directiva desconocida");
	falla("", "m.manifest: el manifiesto no pide ninguna `src` o ninguna `syscall`", "un manifiesto vacío");
	falla("src a.c\n", "m.manifest: el manifiesto no pide ninguna `src` o ninguna `syscall`", "sin syscall");
	falla("syscall x\n", "m.manifest: el manifiesto no pide ninguna `src` o ninguna `syscall`", "sin src");
	char *largo = malloc(2100);
	memset(largo, 'a', 2098);
	memcpy(largo, "src ", 4);
	largo[2098] = '\n';
	largo[2099] = '\0';
	falla(largo, "m.manifest:1: línea demasiado larga", "una línea de más de 1023 bytes");
	free(largo);

	diag("manifest_line sola");
	m = (manifest_t){};
	char l1[] = "   # sólo un comentario";
	ok(manifest_line(&m, l1, "x", 1, err, sizeof err) && m.src.n == 0, "una línea de comentario no agrega nada");
	char l2[] = "header\tinclude/uapi/linux/fs.h   ";
	ok(manifest_line(&m, l2, "x", 2, err, sizeof err) && m.header.n == 1 &&
	           strcmp(m.header.v[0], "include/uapi/linux/fs.h") == 0,
	   "un tab separa la clave del valor");
	char l3[] = "exclude a b";
	ok(!manifest_line(&m, l3, "x", 3, err, sizeof err) &&
	           strcmp(err, "x:3: `exclude` toma un solo valor, hay espacios en `a b`") == 0,
	   "manifest_line devuelve el error con archivo y línea");
	manifest_free(&m);
	return tap_done();
}
