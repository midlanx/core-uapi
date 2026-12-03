# PoC 02 — Extractor de UAPI (C23 + libclang) y crate Rust con ownership

- **Fecha:** 2026-10-12
- **Estado:** ejecutado, cobertura completa de syscalls x86_64. Insumo para el ADR 0002.
  Reemplaza a la PoC 01 ([`06`](06-poc-generador.md)).
- **Reproducir:** `just poc-uapi` (19 verificaciones) · por partes: `just uapi-extract`, `just uapi-rust`
- **Kernel:** submódulo en `3dab139d4` (7.2.0-rc4), `allyesconfig` fuera del árbol (`build/kernel-all`)

## El pipeline, completo

```
linux/  (submódulo, commit fijado)
  │
  │  1. DESCUBRIR   grep de SYSCALL_DEFINE → 107 .c (genéricos + arch/x86/kernel)
  │  2. CONFIGURAR  make O=build/kernel-all LLVM=1 allyesconfig  (-WERROR -RUST -BTF)
  │  3. COMPILAR    make -k <los 107 .o>        → .<obj>.o.cmd por archivo (Kbuild)
  │  4. FLAGS       scripts/clang-tools/gen_compile_commands.py → compile_commands.json
  │  5. TABLA       scripts/syscalltbl.sh syscall_64.tbl → número, nombre, noreturn
  ▼
EXTRACTOR  generator/extractor/   C23 · libclang · Meson · ASan+UBSan · -Werror
  │  por archivo (solo si Kbuild lo compiló: ancla en el .o.cmd)
  │    libclang parsea con los flags EXACTOS de Kbuild (+ fuerza __user = btf_type_tag)
  │    ├─ tipos      firma de __do_sys_X · __user · const · layout de cada struct
  │    ├─ recursos   análisis interprocedural a punto fijo sobre ~6.000 funciones/TU:
  │    │             sumideros (fdget, file_close_fd, copy_*_user, getname…)
  │    └─ retorno    clasifica cada `return`: FD / ERROR / OTRO (punto fijo)
  ▼
build/UAPI.json   EL IR — información, no implementación (~760 KB, una por versión del kernel)
  │               syscalls · parámetros con dirección y semántica · tipos con layout ·
  │               cobertura · archivos omitidos con su motivo · procedencia
  ▼
BACKEND   generator/backend-rust/   Rust · lee nuestro IR, no C
  │    plantillas a mano: arch.rs (instrucción syscall) · fd.rs (OwnedFd, BorrowedFd, Errno)
  ▼
build/rust/midland-uapi/   crate no_std, sin libc, sin std
  ├─ types.rs    148 tipos repr(C) + 991 asserts de layout en tiempo de compilación
  ├─ raw.rs      368 syscalls `unsafe` con los tipos del kernel
  ├─ owned.rs    138 wrappers seguros: OwnedFd · BorrowedFd · &CStr · Result<_, Errno>
  └─ COVERAGE.json   por qué cada syscall tiene (o no) wrapper seguro
  ▼
generator/test-rust/   binario no_std, x86_64-unknown-none: la prueba de punta a punta
```

Escrito a mano: `arch.rs` (convención de llamada de x86_64), `fd.rs` (cómo se representa un fd en
Rust), la lista de sumideros del análisis y la frontera del diseño a mano del backend. Todo lo
demás sale del kernel.

## Resultados (medidos)

| | |
|---|---|
| Archivos con syscalls | 107 · procesados 99 · omitidos 8 (con motivo en el IR) |
| **Syscalls x86_64** | **368 de 368** |
| Parámetros | 1.064 · punteros 382 |
| **Punteros con `__user`** | **382 de 382** |
| Dirección resuelta | 279 de 382 (`in` 214 · `out` 49 · `inout` 16) |
| Prestan fd / consumen fd | 104 parámetros / `close` |
| **Devuelven fd nuevo (`new_fd`)** | **18, sin falsos positivos** (`open`, `openat`, `socket`, `accept`, `dup`, `memfd_create`, `pidfd_getfd`…) |
| Crean fd pero no lo devuelven | `fork`, `vfork`, `clone`, `clone3`, `socketpair` (pidfd / array en memoria) |
| A veces fd, a veces otra cosa | 18 (`bpf`, `seccomp`, `landlock_create_ruleset`… y conservadoras como `epoll_create`) |
| Enteros que son punteros (`hidden_ptr`) | 31 parámetros |
| **Tipos con layout** | **148** (73 anónimos, 5 con bitfields, 1 `packed`, 1 incompleto) |
| **Asserts de layout en Rust** | **991, todos pasan** |
| Wrappers seguros generados | **138 de 368** |
| Tiempo: configurar + compilar + extraer | ~85 s (extractor ~80 s con sanitizers) |
| Código | extractor + backend + plantillas: ~2.300 líneas · crate generado: ~6.800 |
| Binario de prueba | 8.952 bytes, estático, `EXEC`, 0 símbolos indefinidos |

## Lo que el oráculo de layout atrapó

**Un bug real del extractor.** libclang da el **mismo USR** a uniones anónimas hermanas (medido en
`bpf_attr`). Deduplicar por USR las fusionaba: en `anon_51` los tres miembros anónimos apuntaban a
la misma unión de 4 bytes y la de 48 se perdía. Los offsets coincidían; el **tamaño** no, y el
assert no compiló. Corregido identificando los anónimos por USR + ubicación exacta. Aparecieron 33
tipos que antes se fusionaban en silencio. **Sin los asserts, esto era corrupción de memoria en
`bpf()`.**

## Hallazgos

**El contrato de syscalls no está todo en `include/uapi`.** 13 de los 148 tipos se definen en
headers internos o **dentro de un `.c`**: `sockaddr`, `user_msghdr`, `mmsghdr` (`linux/socket.h`),
`sigaction` (`linux/signal_types.h`), `linux_dirent64`, `file_handle`, `sched_param`, `sigset_t`…
y `linux_dirent` (`fs/readdir.c`), `__aio_sigset` (`fs/aio.c`). `headers_install` nunca las exporta;
por eso cada libc las copia a mano. El extractor las saca con su layout real y las marca.

**"Crea un fd" no es "devuelve un fd".** `fork` crea un pidfd y devuelve un pid; `pipe2` crea dos
fds y devuelve 0. Envolver eso en `OwnedFd` habría cerrado un pid como si fuera un fd. Se resolvió
clasificando cada `return`: el kernel moderno devuelve fds con `FD_ADD` (una *statement expression*
que termina en `fd_install`) o con el idioma clásico `fd = get_unused_fd_flags(); … return fd;`.

**libclang inventa flags.** Para un archivo que no está en `compile_commands.json` (`mm/nommu.c`),
`clang_CompilationDatabase_getCompileCommands` **interpola** un comando a partir de archivos vecinos.
El extractor solo procesa archivos con `.o.cmd` de Kbuild.

**libclang pierde `__user` y `const`.** `clang_getPointeeType` devuelve el apuntado sin el tag y sin
`const`; dentro de un typedef (`cap_user_header_t`) el tag desaparece del todo. Se resolvió: `const`
del puntero canónico, `__user` del tipo completo, y para typedefs, de los **tokens** de la
declaración (`clang_tokenize`, antes de expandir macros).

**libclang deletrea los miembros anónimos** como `union X::(anonymous at …)` en lugar de `""`.

**El kernel compila con `-funsigned-char`:** `char` es `u8`.

**El contrato del kernel no es el de POSIX:** `write(unsigned int fd, …)` contra `write(int fd, …)`.

## La frontera del diseño a mano

Un wrapper sin `unsafe` promete que no se puede romper la memoria ni la propiedad de los fds. Estas
37 syscalls no lo pueden prometer aunque sus argumentos sean escalares, y van a mano en L2:

| Motivo | Syscalls |
|---|---|
| Cambian el mapa o la protección de la memoria | `mmap`, `munmap`, `mremap`, `mprotect`, `pkey_mprotect`, `madvise`, `brk`, `mseal`, `map_shadow_stack`, `shmat`, `shmdt`, `remap_file_pages` |
| Crean o reemplazan procesos, o tocan el contexto | `clone`, `clone3`, `fork`, `vfork`, `execve`, `execveat`, `rt_sigreturn`, `set_tid_address`, `arch_prctl`, `prctl` |
| Punteros disfrazados convertidos en otro archivo | `ptrace` |
| Cierran o pisan fds por número | `close_range`, `dup2`, `dup3` |
| Hardware o segmentación | `iopl`, `ioperm`, `modify_ldt` |
| Código arbitrario en el kernel | `init_module`, `finit_module`, `delete_module`, `kexec_load`, `kexec_file_load`, `reboot` |
| Trampolines de uprobes | `uprobe`, `uretprobe` |

Las otras 193 sin wrapper seguro: 178 reciben punteros sin semántica todavía (buffers, structs de
entrada/salida) y 15 tienen enteros que el kernel usa como punteros.

## Límites

- **103 punteros sin dirección.** `put_user`/`get_user` son ensamblador inline (el AST no ve una
  llamada); y buffers como el de `read` se escriben vía `file->f_op->read`, un puntero a función.
- **Pares puntero + longitud.** El IR no sabe que `write(buf, count)` es un slice: `read`/`write`
  van por `raw`. Es el próximo paso de mayor rendimiento (178 syscalls esperan semántica de punteros).
- **El análisis no es sensible al flujo.** Cuando el kernel reusa una variable `error` para el fd y
  para un 0 de una función auxiliar (`epoll_create`, `eventfd`, `perf_event_open`), la syscall queda
  como "a veces fd". El error es conservador: nunca se envuelve como `OwnedFd` algo que no es fd.
- **`dfd`/`AT_FDCWD`.** Los `dfd` no se clasifican como fd (llegan a `fdget_raw` vía un campo de
  struct), y cuando sí (`fanotify_mark`), `BorrowedFd` no representa `AT_FDCWD`. Hace falta un tipo
  propio (`AtDir`).
- **Solo x86_64, solo syscalls.** Faltan: constantes y enums, números de ioctl, io_uring, otras
  arquitecturas (arm64 no tiene `.tbl`).
- **BTF todavía no participa.** libclang ya da los layouts del compilador; BTF queda como segundo
  oráculo, independiente, contra el kernel compilado.

## Bootstrap

El extractor (C) y el backend (Rust) son herramientas del host: usan la libc y la `std` de la
máquina de build. No entregan código a Midland; producen archivos. El backend no depende del crate
`libc`. El crate generado y el binario de prueba sí son `-none` y sin libc.
