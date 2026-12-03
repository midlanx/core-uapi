# PoC 01 — Generador de UAPI desde el AST de Clang

- **Fecha:** 2026-10-12
- **Estado:** ejecutado, con resultado. **Reemplazada por la PoC 02** ([`07-poc-extractor.md`](07-poc-extractor.md)):
  el generador pasó a C23 + libclang y la salida a un IR + crate Rust. El código de esta PoC se
  borró; se conserva el documento por sus hallazgos.
- **Kernel:** submódulo en `3dab139d4` (7.2.0-rc4), configurado fuera del árbol (`O=build/kernel`)

## La pregunta

¿Se puede generar, sin escribir parsers de C, una librería C23 de syscalls tipadas —entrada,
syscall, salida— con el tooling del propio kernel, y usarla para un binario sin libc?

## Cómo funciona

```
linux/scripts/syscalltbl.sh   ──► números + __SYSCALL_NORETURN       (tooling del kernel)
make O=build/kernel LLVM=1    ──► .<obj>.o.cmd con los flags exactos  (Kbuild)
clang -ast-dump=json          ──► __do_sys_*: firma real + __user     (Clang es el parser)
        -ast-dump-filter=__do_sys_
        -DCONFIG_DEBUG_INFO_BTF -DCONFIG_PAHOLE_HAS_BTF_TAG
generator/ (Rust)             ──► build/uapi/include/midland/sys.h + manifest.json
generator/runtime/ (a mano)   ──► midland_syscallN (asm x86_64) + _start
```

Lo único escrito a mano es la convención de llamada de la arquitectura (`syscall.h`, ~60 líneas)
y `_start`. Todo lo demás sale del kernel.

## Resultados (medidos)

| | |
|---|---|
| Fuentes del kernel procesadas | 4 (`fs/read_write.c`, `fs/open.c`, `kernel/exit.c`, `kernel/sys.c`) |
| Syscalls en la tabla x86_64 (sin `ni_syscall`) | 368 |
| **Generadas con firma tipada** | **60** |
| Omitidas (reciben struct/union) | 16 |
| Sin fuente (su `.c` no se procesó) | 292 |
| Tiempo: configurar kernel + 4 objetos | ~8 s |
| Tiempo: generador | ~1,5 s |
| Binario de prueba | **2.272 bytes**, estático, 0 símbolos indefinidos, sin `PT_INTERP` ni `PT_DYNAMIC` |

El binario de prueba usa solo los wrappers generados: escribe en stdout, lee su pid, abre y
cierra `/dev/null`, recibe `-EBADF` de `close(9999)` (sin `errno`) y sale con 42.

## Supuestos que la PoC cerró

1. **`__user` sobrevive en el AST.** Forzando `CONFIG_PAHOLE_HAS_BTF_TAG` al pedir el AST,
   `__user` se expande a `btf_type_tag("user")` (`include/linux/compiler_types.h:68`) y Clang lo
   conserva en el tipo. **Cada puntero de las 60 syscalls quedó marcado**, sin heurísticas. El spike
   de BTF lo había descartado porque las distros compilan con GCC; acá el compilador lo elegimos.
2. **Las firmas reales salen del AST.** `SYSCALL_DEFINEn` se expande a `__do_sys_X(...)` con los
   tipos resueltos. `SYSCALL_DEFINE0` en x86 da `__do_sys_X(const struct pt_regs *__unused)`.
3. **Los números y el `noreturn` salen del kernel.** `scripts/syscalltbl.sh` marca `exit` y
   `exit_group` como `__SYSCALL_NORETURN`; el generador emite `[[noreturn]]` (C23).
4. **Clang acepta `x86_64-unknown-linux-none`** y `lld` linkea el binario sin el `ld` de GNU.
5. **El submódulo queda intacto:** Kbuild con `O=` deja todo en `build/kernel`.
6. **El generador no arrastra el crate `libc`:** sus dependencias son `serde_json`, `itoa`, `memchr`,
   `serde_core`, `zmij`. Lo único que toca glibc es la `std` del host (excepción de bootstrap).

## Hallazgos que no esperábamos

**El contrato del kernel no es el contrato de POSIX.** Comparado contra nolibc, que está escrito a
mano en el árbol:

| | generado (kernel) | nolibc (POSIX) |
|---|---|---|
| `write` | `long (unsigned int fd, const char *buf, unsigned long count)` | `ssize_t (int fd, const void *buf, size_t count)` |
| `openat` | `long (int dfd, const char *filename, int flags, unsigned short mode)` | `int (int dirfd, const char *path, int flags, mode_t mode)` |
| `lseek` | `long (unsigned int fd, long offset, unsigned int whence)` | `off_t (int fd, off_t offset, int whence)` |

En x86_64 son compatibles a nivel binario (todo viaja en registros de 64 bits), pero son **dos
contratos distintos**. Es evidencia directa de las dos capas: lo generado es la UAPI tal cual, y la
fachada libc es una capa fina que traduce a la forma de POSIX. nolibc además no implementa
`exit_group` ni `getresuid`, que salieron generados.

**Clang solo desazucara el nivel superior de un tipo.** `size_t` sale como `unsigned long`, pero
`loff_t __user *` quedaba como `loff_t *` (el puntero no es typedef). Los typedefs internos del
kernel no existen fuera de él. Se resolvió pidiéndole al AST el `TypedefDecl` de cada nombre
(3 casos: `loff_t`, `uid_t`, `gid_t`).

**Los nombres de la tabla son los del kernel, no los de POSIX.** `uname` es `sys_newuname`. La
fachada POSIX va a necesitar una tabla explícita de alias.

**git.kernel.org no soporta `--filter`** (de la sesión del submódulo, se repite acá porque afecta al
CI del generador).

## Lo que la PoC NO cubre

- **Structs.** Las 16 omitidas reciben `iovec`, `rlimit`, `open_how`, `utsname`… Hace falta emitir
  las definiciones UAPI y verificar su layout (BTF como oráculo, o `offsetof`/`sizeof` compilado).
- **Cobertura completa.** Solo 4 de los 163 archivos con `SYSCALL_DEFINE`. El siguiente paso es
  descubrirlos solos (vía `compile_commands.json` o el AST) en vez de pasarlos a mano.
- **Otras arquitecturas.** Solo x86_64; arm64 no tiene `.tbl` (usa `asm-generic/unistd.h`).
- **ioctl, io_uring, los `__u64` que son punteros.**
- **La fachada POSIX** (`errno`, alias, `int fd`) y el contrato de runtime (`malloc`, `pthread`).
- **Benchmark** contra la syscall cruda (regla 8). El wrapper es `static inline` y debería
  compilar a la misma instrucción; falta medirlo.
- **Config del kernel.** Se usó `defconfig`; syscalls en archivos que esa config no compila no
  tienen `.cmd`. Para cobertura total, `allyesconfig`.
