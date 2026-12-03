# La UAPI y el binario — investigación

Todo lo de acá está medido sobre el árbol real: **Linux 7.2.0-rc4**, commit `3dab139d4`,
clonado en `/linux`. Los números son de contar, no de estimar. Lo verificado en la web
lleva fuente. Lo que es inferencia mía está marcado.

Fecha: 2026-07-25.

---

## 1. Qué exige el kernel para ejecutar un binario

Esta es la mejor noticia de toda la investigación. El contrato de arranque es **diminuto**.

`fs/binfmt_elf.c:855-867` — las comprobaciones son cinco líneas:

| Campo | ¿Se valida? |
|---|---|
| `e_ident[0..3]` = `\x7fELF` | **Sí** (`:857`) |
| `e_type` ∈ {`ET_EXEC`, `ET_DYN`} | **Sí** (`:860`) |
| `e_machine` == `EM_X86_64` | **Sí** (`:862`) |
| `e_phentsize` == 56 | **Sí** (`:531`) |
| `e_phnum` ∈ 1..1024 | **Sí** (`:536-538`) |
| `e_entry` < `TASK_SIZE` | **Sí** (`:1280`) |
| `e_ident[EI_CLASS]`, `EI_DATA`, `EI_VERSION`, `EI_OSABI` | **No** |
| `e_version`, `e_ehsize`, `e_flags` | **No** |
| `e_shoff`, `e_shnum`, `e_shentsize`, `e_shstrndx` | **No** |

**El kernel nunca lee la section header table.** Puede estar corrupta o ausente.

Program headers que procesa: `PT_LOAD` (el único obligatorio de facto), `PT_INTERP` (opcional),
`PT_GNU_STACK` (opcional; default NX en x86-64), `PT_GNU_PROPERTY` (**no-op en x86**: solo arm64
selecciona `ARCH_USE_GNU_PROPERTY`, `arch/arm64/Kconfig:67`).

**Ignorados por completo:** `PT_DYNAMIC`, `PT_PHDR`, `PT_TLS`, `PT_NOTE`, `PT_GNU_RELRO`,
`PT_GNU_EH_FRAME`. `PT_TLS` **no aparece ni una vez** en `fs/binfmt_elf.c`.

### El mínimo absoluto

```
Elf64_Ehdr con: magic, e_type, e_machine, e_entry, e_phoff, e_phentsize=56, e_phnum=1..1024
>= 1 Elf64_Phdr PT_LOAD con p_filesz <= p_memsz
```

Sin section headers, sin `.dynamic`, sin símbolos, sin `PT_INTERP`, sin `PT_TLS`,
sin `.init_array`, sin `main`, sin TCB.

### Lo que NO es del kernel — confirmado con evidencia negativa

| Se cree requisito de Linux | Realidad |
|---|---|
| `/lib64/ld-linux-x86-64.so.2` | **Ese string no existe en el kernel.** Es lo que GCC escribe por default (psABI) |
| `__libc_start_main` | Cero apariciones. El kernel salta directo a `e_entry` (`:1379`) |
| El símbolo `main` | No existe para el kernel. `e_entry` es un offset numérico |
| `.init_array` / `.fini_array` | Secciones. El kernel no lee section headers. Las recorre el CRT de userspace |
| `errno` | **El kernel no tiene concepto de errno.** Devuelve el error negativo en `%rax` |
| Layout del TCB, canary en `%fs:0x28` | Convención glibc + compilador. El kernel solo ofrece `ARCH_SET_FS` con un valor **opaco** |
| PLT / GOT | Cero apariciones. **El kernel no procesa ni una relocación jamás** |

Sobre TLS, `arch/x86/kernel/process_64.c:904-905` — la validación completa de `ARCH_SET_FS`:

```c
if (unlikely(arg2 >= TASK_SIZE_MAX))
        return -EPERM;
```

Eso es todo. Un número de 64 bits que va a un MSR. **Todo el edificio de `struct pthread`
como TCB, con `pthread_self()`, el canary y el `errno` por thread, es un contrato entre glibc
y el compilador que se cuela como si fuera requisito del sistema.**

### El contrato de arranque real: el stack inicial

`fs/binfmt_elf.c:164-364` (`create_elf_tables`). De dirección baja a alta:

```
%rsp ──►  argc                    (8 bytes, alineado a 16)
          argv[0..argc-1], NULL
          envp[0..envc-1], NULL
          auxv[] pares (a_type, a_val), terminado en AT_NULL
          padding
          16 bytes aleatorios      ← AT_RANDOM
          "x86_64\0"               ← AT_PLATFORM
          strings de argv, envp, filename
```

Estado garantizado en `_start`: `%rsp` alineado a 16 con `argc` en `[%rsp]`, todos los GPRs
en **0 excepto `%rax`** (indefinido: *"ax gets execve's return value"*, `arch/x86/include/asm/elf.h:155`),
`DF=0`, **`FSBASE=0` — no hay TLS**, sin heap, x87/SSE reseteados, CET deshabilitado.

**Este layout es el contrato de 30 años.** Es estable, chico y está documentado por el propio
kernel en `tools/include/nolibc/crt.h:70-97`.

### auxv — 24 entradas en x86-64

Imprescindibles para un runtime sin libc (nada más te las puede dar):

- **`AT_RANDOM`** — 16 bytes de entropía sin hacer syscall
- **`AT_SYSINFO_EHDR`** — la única forma de encontrar el vDSO
- **`AT_MINSIGSTKSZ`** — `MINSIGSTKSZ` compilado miente en CPUs con AVX-512
- `AT_PHDR`/`AT_PHENT`/`AT_PHNUM` — para auto-relocalizarse (static-PIE) y encontrar tu `PT_TLS`
- `AT_ENTRY` — permite calcular el load bias
- `AT_BASE` — **0 ⇒ sos estático**. Es la señal canónica
- `AT_SECURE` — obligatorio consultarlo antes de leer env vars con efecto de seguridad

### vDSO: opcional

Se puede deshabilitar en boot (`vdso=0`, `arch/x86/entry/vdso/vma.c:300-305`) y el programa
arranca igual. Expone `clock_gettime`, `gettimeofday`, `getcpu`, `time`, `clock_getres`,
`getrandom`, y futex robusto. **Es puramente optimización de latencia.** La instrucción
`syscall` entra en `entry_SYSCALL_64` sin pasar por el vDSO.

---

## 2. La superficie de la UAPI, en números

| Métrica | Valor |
|---|---:|
| Syscalls x86_64 | **385** |
| Syscalls arm64 | **326** |
| Syscalls solo-x86_64 (no en arm64) | 66 |
| `SYSCALL_DEFINEn()` en el árbol | 789 (en 163 archivos) |
| Headers en `include/uapi` | **950** |
| Líneas en `include/uapi` | **219.673** |
| Structs UAPI únicas | 5.158 |
| `#define` en UAPI | 31.962 |
| Definiciones de ioctl en `include/uapi` | **~2.563** |
| ...en todo el árbol | 3.470 |

`include/uapi/linux/` es el 75,5% de las líneas; `drm/` el 13,5% con solo 34 archivos
(870 líneas/header). Los 25 headers más grandes son el **28,5% del total con el 2,6% de los
archivos** — distribución fuertemente Pareto. `nl80211.h` solo son 9.080 líneas.

### La tabla de syscalls es parseable, con trampas

Formato: `<number> <abi> <name> <entry point> [<compat> [noreturn]]`. El kernel mismo la parsea
con shell (`scripts/syscallhdr.sh`). Pero un parser ingenuo se rompe con:

- **Whitespace inconsistente** — la línea de `mseal` en `cat -A` es `462 ^Icommon  mseal^I^I^Isys_mseal$`: número, **espacio**, tab, `common`, **dos espacios**. Split por tab estricto falla
- Aridad variable de 3 a 6 campos; 16 líneas sin entry point (slots muertos: `create_module`, `nfsservctl`…)
- Tres ABIs en un archivo (`common`/`64`/`x32`)
- **arm64 no usa `.tbl`** — usa `asm-generic/unistd.h`, que requiere preprocesado C real
- **La tabla no contiene los tipos de los argumentos.** Para eso hay que parsear 789 `SYSCALL_DEFINEn()` en 163 archivos. Ese es el trabajo pesado real

---

## 3. ioctl: por qué se rompe la generación automática

Este es el punto donde tu experimento chocó, y **no fue por ignorancia. Es estructural.**

De 2.563 ioctls, 1.208 tienen un tipo struct/union resoluble. De esos:

| Categoría | Cantidad | % |
|---|---:|---:|
| Con struct/union anidada | 248 | 20,5% |
| Con union adentro | 101 | 8,4% |
| Con array flexible / VLA | 42 | 3,5% |
| **Con puntero C crudo (`T __user *`)** | **115** | **9,5%** |
| **Con `__u64` usado como puntero** | **146** | **12,1%** |
| **TOTAL con puntero en el payload** | **260** | **21,5%** |

Los 260 se parten en dos problemas de naturaleza distinta:

1. **115 con puntero C crudo.** Detectables por sintaxis, marcados con `__user`. Un generador
   al menos *los ve*.
2. **146 con `__u64` como puntero.** **Invisibles a cualquier parser de tipos.**
   `__u64 buffers_ptr;` es sintácticamente idéntico a `__u64 flags;`. Solo se distinguen por
   convención de nombre o leyendo el comentario. Y **es el idioma moderno del kernel** — se usa
   `__u64` precisamente para que la struct tenga el mismo layout en 32 y 64 bits. **Está
   creciendo, no desapareciendo.**

El caso patológico, `DRM_IOCTL_I915_GEM_EXECBUFFER2`:

```c
struct drm_i915_gem_execbuffer2 {
	__u64 buffers_ptr;      /* puntero a array de gem_exec_object2 */
	__u32 buffer_count;
	__u64 cliprects_ptr;    /* array de drm_i915_gem_exec_fence, O UN
	                           i915_user_extension, SEGÚN flags */
	__u64 flags;
```

`cliprects_ptr` apunta a **tipos distintos según el valor de otro campo**, y una de las
opciones es una lista enlazada. Es un grafo de punteros con tagged union en userspace.
No hay forma de generar eso desde el header. Nunca la va a haber.

Además: **42 ioctls tienen arrays flexibles** donde el tamaño real es `sizeof(struct) + count *
sizeof(item)`, pero `_IOW` codifica un tamaño **fijo** en el número de ioctl. El campo `size`
del número de ioctl es mentira.

### rustix llegó a la misma conclusión

El módulo `rustix::ioctl` se titula literalmente **"Unsafe `ioctl` API"**, y justifica:

> *"it is impossible to make a safe interface for every `ioctl` call, as they all have wildly
> varying semantics. This module provides an unsafe interface to write your own `ioctl` API."*

El patrón que eligieron —un tipo por cada ioctl, con trait unsafe y helpers `Getter`/`Setter`—
es el estado del arte, y es **trabajo manual por cada ioctl**.

---

## 4. io_uring no son 3 syscalls

Contarlo como "3 syscalls" subestima la superficie por dos órdenes de magnitud:

| | Cantidad |
|---|---:|
| Syscalls | 3 (`setup`, `enter`, `register`) |
| **Opcodes de operación** (`IORING_OP_*`) | **65** |
| Opcodes de `io_uring_register` | 40 |
| Flags `IORING_SETUP_*` | 21 |
| Símbolos `IORING_*` únicos | 237 |

39 de los 65 opcodes (60%) tienen nombre idéntico a una syscall. Los 26 restantes:
variantes con recursos registrados (`read_fixed`, `send_zc`…), primitivas del anillo
(`poll_add`, `msg_ring`, `link_timeout`…), y **`URING_CMD`/`URING_CMD128`: un túnel genérico
que reexpone ioctls de driver por el anillo.** Toda la complejidad de §3 vuelve a entrar por ahí.

`io_uring_register` es efectivamente **una segunda tabla de syscalls multiplexada dentro de una
syscall**, con la misma estructura que un espacio de ioctls: opcode + puntero opaco + count.

Y rustix vuelve a decir lo mismo:

> *"io_uring operates on raw pointers and raw file descriptors. Rustix does not attempt to
> provide a safe API for these, because the abstraction level is too low for this to be
> practical. **Safety should be introduced in higher-level abstraction layers.**"*

---

## 5. `rust/uapi` del kernel: qué es realmente

**Es un cascarón de 40 líneas que incluye output de bindgen.**

`rust/uapi/lib.rs` termina en:
```rust
include!(concat!(env!("OBJTREE"), "/rust/uapi/uapi_generated.rs"));
```

Y su docstring dice para qué existe:

> *"This crate may be used directly by **drivers that need to interact with userspace APIs**."*

`rust/uapi/uapi_helper.h` — la lista **completa**, 8 headers:

```c
#include <uapi/asm-generic/ioctl.h>
#include <uapi/drm/drm.h>
#include <uapi/drm/nova_drm.h>
#include <uapi/drm/panthor_drm.h>
#include <uapi/linux/android/binder.h>
#include <uapi/linux/mdio.h>
#include <uapi/linux/mii.h>
#include <uapi/linux/ethtool.h>
```

**8 de 950 = 0,84% de la superficie.** Y no es una selección de los headers "importantes":
son exactamente los que necesitan los 3–4 drivers Rust que existen (nova y panthor en DRM,
binder, PHY/ethtool en red). **No hay `fs.h`, ni `io_uring.h`, ni `kvm.h`, ni `bpf.h`, ni
`netlink.h`.** Comparación: `bindings_helper.h` (API interna) incluye 71 headers. Ratio 8,9:1.

### Por qué existe `rust/helpers/` y por qué no aplica al puente

63 archivos `.c`, 2.812 líneas, 190 funciones `rust_helper_*`. La razón, textual en
`rust/helpers/helpers.c`:

> *"Non-trivial C macros cannot be used in Rust. Similarly, inlined C functions cannot be
> called either. This file explicitly creates functions ('helpers') that wrap those."*

El problema de fondo: **una macro o una `static inline` no tiene símbolo de enlace.** Rust
puede llamar a `printk()` porque existe como símbolo; no puede llamar a `spin_lock()` porque
es una macro que se expande distinto según tres `CONFIG_`.

**Esto no transfiere al puente kernel↔userspace, por dos razones:**

1. En el borde de syscall **no hay nada a qué enlazar**. Una syscall es una *instrucción*,
   no una llamada a función. No existe la función C que envolver.
2. Los headers UAPI casi no tienen `static inline` — son structs, enums y `#define` de
   constantes. bindgen los digiere bien. Los dos únicos huecos reales son las macros `_IO*`
   (que son aritmética, por eso `asm-generic/ioctl.h` está en la lista) y los `__u64`-como-puntero
   de §3, que **no llevan información de tipo alguna**.

---

## 6. El contrato de estabilidad no es lo que parece

`Documentation/ABI/` tiene 6.288 entradas `What:`. Distribución:

| Nivel | Entradas | % |
|---|---:|---:|
| `stable/` | 736 | **11,7%** |
| `testing/` | 5.331 | **84,8%** |
| `obsolete/` | 179 | 2,8% |
| `removed/` | 42 | 0,7% |

**El 84,8% de la ABI documentada está en `testing/`, no en `stable/`.** Ratio 1:7,2.
Y esas entradas cubren mayormente sysfs/debugfs — **las syscalls y los headers de
`include/uapi` no están inventariados ahí**. Su contrato es implícito y más fuerte.

`Documentation/process/stable-api-nonsense.rst` **no es** el documento de la regla — es lo
contrario, es sobre por qué el kernel *no* tiene API interna estable. Pero delimita el alcance:

> *"The kernel to userspace interface... is **very** stable over time, and **will not break**.
> I have old programs that were built on a pre 0.9something kernel that still work just fine."*

La regla está en `Documentation/process/handling-regressions.rst:572`, con citas de Linus.
Y en `:725-727` está la precisión que más importa:

> *"Note that the rule is about breaking **users**, not breaking user space per se"*

**El contrato no está atado a lo que dice `include/uapi`, sino al comportamiento observado por
programas reales.** Un header formalmente `obsolete` es irrompible si alguien lo usa; un ioctl
que nadie llama puede cambiarse. **No hay ningún artefacto machine-readable que codifique la
regla.** Solo prosa y `Documentation/ABI/`.

Consecuencia para Midland: **el contrato que heredamos es real pero no verificable
automáticamente.** Si queremos la garantía de 30 años del lado nuestro, la tenemos que
codificar nosotros — nadie nos la va a dar en un archivo.

---

## 7. La lección de Android no es sobre bionic

Pregunta: ¿por qué un binario de Android no corre en un Linux normal?

**No es por bionic.** Es, en orden de importancia:

**Causa #1 — `DT_INTERP`.** Del [README oficial de bionic](https://android.googlesource.com/platform/bionic/+/master/README.md):

> *"When you run a dynamically-linked executable, its ELF file has a `DT_INTERP` entry that
> says 'use the following program to start me'. On Android, that's either `linker` or `linker64`."*

El path es `/system/bin/linker64`. En un Linux normal **ese path no existe, y el kernel rechaza
el binario en `execve`, antes de llegar a ninguna función de libc.**

Causa #2 — bionic es ABI-incompatible con glibc.
Causa #3 — el resto del contrato: layout `/system`, propiedades, Binder, SELinux, servicios.

Que hacen falta las tres lo prueba la existencia de
[android2gnulinux](https://github.com/Cloudef/android2gnulinux): una capa de compatibilidad
completa. No alcanza con tener la libc — hay que emular el entorno.

**Implicación directa para Midland:** el ABI de un binario **no es la libc**. Es
*intérprete declarado + layout del filesystem + servicios + libc*. Y `DT_INTERP` es
**el único campo de metadata de ELF que el kernel realmente hace cumplir**.

Si un binario de Midland declara su propio intérprete, **el aislamiento del ecosistema glibc lo
hace cumplir el kernel, gratis, en `execve`**. Y obtenemos el problema simétrico: nada de Linux
corre en Midland sin el sandbox legacy — que es exactamente el diseño.

Matiz: eso aplica a binarios **dinámicos**. Un binario nativo estático no tiene `PT_INTERP`,
así que ahí el aislamiento viene por otro lado (no tiene dependencias que confundir). O sea:
`DT_INTERP` es el mecanismo del **sandbox legacy**; el nativo se aísla por ser estático.

Lo otro que Android enseña: bionic **sí rompe compatibilidad, pero versionada por API level**
(`targetSdkVersion`). Es el mismo mecanismo que `@available` de Apple, aplicado a una libc.
Y el conteo de funciones de bionic creció de 803 a 1.278 a lo largo de una década — **una libc
no se termina, se completa durante años.**

---

## 8. Enforcement del manifiesto sin parchear el kernel

Rule 4 dice que el binario declara capabilities y el sistema las verifica antes de ejecutar.
¿Se puede hoy?

### Lo que SÍ se puede

**Verificar firma antes de ejecutar.** Resuelto, tres caminos: IMA appraisal
(`appraise func=BPRM_CHECK appraise_type=sigv3`), IPE (`op=EXECUTE` + `fsverity_signature`),
o BPF LSM.

**BPF LSM es la pieza clave.** `CONFIG_BPF_LSM` (`kernel/bpf/Kconfig:92-102`) expone **los 277
hooks** de `lsm_hook_defs.h` (menos 13 en lista negra). `bprm_check_security` es sleepable y
puede devolver `-EPERM`, que se propaga limpio hasta `execve()` (`fs/exec.c:1684`).

Y existen kfuncs sleepable para exactamente este caso: `bpf_get_fsverity_digest`,
`bpf_get_file_xattr`, `bpf_verify_pkcs7_signature`, `bpf_lookup_user_key`.

**El ejemplo canónico ya está en el árbol**, `tools/testing/selftests/bpf/progs/test_sig_in_xattr.c`:

```c
SEC("lsm.s/file_open")
int BPF_PROG(test_file_open, struct file *f)
{
	ret = bpf_get_fsverity_digest(f, &digest_ptr);
	if (ret < 0) return 0;
	ret = bpf_get_file_xattr(f, "user.sig", &sig_ptr);
	if (ret < 0) return -EPERM;
	trusted_keyring = bpf_lookup_user_key(user_keyring_serial, 0);
	return bpf_verify_pkcs7_signature(&digest_ptr, &sig_ptr, trusted_keyring);
}
```

**Traducir entitlements a restricciones efectivas.** Landlock ABI 10 (17 derechos FS,
4 de red, 2 scopes) + seccomp. Ambos irrevocables tras `no_new_privs` y **heredados por exec**
(el filtro seccomp vive en `task_struct` y `fs/exec.c` **no lo limpia nunca**).

### Los huecos, sin maquillar

**Hueco 1: el kernel no lee metadata del ELF.** `PT_NOTE` no se toca en exec.
`PT_GNU_PROPERTY` solo en arm64 y solo para BTI. **Los entitlements tienen que vivir en
xattrs** — con todo lo que implica: se pierden en `cp` sin `-a`, en `tar` sin `--xattrs`, en
casi todo pipeline de build y en muchos filesystems y transportes. Apple los mete dentro del
Mach-O firmado. En Linux **no hay equivalente in-band**.

**Hueco 2 — el estructural.** El hook que ve el binario (`bprm_check_security`) **solo puede
vetar**. El mecanismo que aplica restricciones finas (Landlock, seccomp) **solo puede
autoaplicarse antes del exec** — `landlock_restrict_self()` afecta a `current`.

> **No existe un punto donde el kernel diga "este binario declara X, por lo tanto le instalo
> el sandbox Y".** Eso es exactamente lo que hace AMFI en macOS, y es lo que falta.

Consecuencia práctica: **el loader tiene que ser cómplice**. Si alguien hace `execve()` directo
salteando el loader, el BPF LSM puede decir que no, pero no puede *confinar* al proceso que
entra.

**Hueco 3: la política de BPF LSM es revocable.** Vive mientras viva el `bpf_link`. Se puede
pinear en bpffs, pero `BPF_LINK_DETACH` la desconecta y no hay firma de la política ni versión
monótona. IPE sí tiene ambas (PKCS#7 + versión estrictamente creciente anti-rollback). Y hay
una ventana en el arranque temprano donde no hay política.

**Hueco 4: vocabulario fijo.** Capabilities son **41 bits inmutables** — no se puede inventar
`com.midland.camera`. Landlock no filtra por IP (solo puertos), no cubre IPC System V, tiene
**máximo 16 capas apiladas**. seccomp **no puede dereferenciar punteros**, así que no filtra
por path.

**Hueco 5: `memfd` + `mprotect`.** Verificar en exec no alcanza: un binario autorizado puede
`memfd_create` + escribir código + `mprotect(PROT_EXEC)`. Los hooks existen (`mmap_file`,
`file_mprotect`) pero hay que cubrirlos uno por uno y cada uno rompe JITs.

**El hueco 2 es el único caso legítimo y bien delimitado para un parche al kernel en todo el
proyecto.** Y es lo bastante concreto y general como para que un día pueda ir upstream.

---

## 9. Estado del arte del userspace Rust sin libc (julio 2026)

| Pieza | Madurez |
|---|---|
| `linux-raw-sys` 0.12.1 (dic-2025) | ✅ Sólido. bindgen offline, 19 arquitecturas, cadencia mensual. **Sin CHANGELOG ni releases publicadas** |
| `rustix` 1.1.4 (feb-2026), backend `linux_raw` | ✅ Sólido. Bytecode Alliance. En producción: wasmtime, Firefox. Deps del backend raw: solo `bitflags` + `linux-raw-sys` |
| `origin` | ✅ Funciona **en stable**. Startup + hilos sin libc. Ejemplo `tiny`: **408 bytes** |
| `Eyra` + `c-ward` | 🟡 Corre ripgrep, tokio, nushell. **Nightly-only, sin dynamic linking**, su autor dice que no está listo |
| `origin-studio` | 🔴 **Demo.** 36 estrellas, `std` incompleto, "overall experimental" |
| `x86_64-unknown-linux-none` | 🔴 Tier 3, **sin `std` NI `alloc`**, un mantenedor, sin binarios precompilados |
| `rustix-uring` | 🟡 Sin release desde abr-2025 |

### `std` de Rust sin libc: no hay plan

El issue canónico ([rfcs#2610](https://github.com/rust-lang/rfcs/issues/2610)) está abierto
**desde diciembre de 2018**. Del equipo de libs (tgross35):

> *"there isn't an actual plan, nobody really knows what the result would look like."*

Y `restricted_std` es inutilizable: hay que ponerlo en **todos** los crates del árbol, sin
forma de propagarlo a las dependencias.

**Cualquier plan de Midland que dependa de que upstream resuelva esto es un plan sin fecha.**
Además, el crate `libc` **le dice al compilador que linkee `c` por default** — con solo tenerlo
en el árbol de dependencias ya arrastrás el link, uses o no sus funciones.

### Nadie resolvió la generación automática de APIs idiomáticas

Google puso [$1M en la Rust Foundation](https://thenewstack.io/google-spends-1-million-to-make-rust-c-interoperable/)
y [Crubit](https://github.com/google/crubit) apunta a un MVP **comparable a bindgen**. No a
generar APIs idiomáticas. Y no acepta contribuciones externas.

Seis papers 2023–2026 sobre C→Rust idiomático reportan el mismo muro. La formulación más clara
([Abubalay](https://www.abubalay.com/blog/2020/08/22/safe-bindings-in-rust)): **la información
necesaria para escribir la API segura no está en el header.** Falta:

1. **Ownership** — quién libera, cuándo, con qué función
2. **Precondiciones** — "llamar una sola vez", "no pasar null", "válido solo entre init y shutdown"
3. **Lifetimes / aliasing** — cuánto vive el puntero devuelto

Ninguna de las tres es expresable en C.

**El patrón que funciona es el de rustix, y es de dos capas:**

```
linux-raw-sys   ← bindgen, offline, versionado, sin API
     ↓
rustix          ← API idiomática, ESCRITA A MANO
```

rustix tiene **2.207 commits** para cubrir ~20 módulos. Ese es el orden de magnitud del
esfuerzo por área de superficie.

### La advertencia que hay que tomar como dato de diseño

sunfishcode, autor de rustix/Eyra, sobre su propio trabajo:

> *"Eyra also has a lot of `unsafe` code (**it's unavoidable for implementing a libc**). Until
> this code has been more thoroughly proven, it's not realistic to consider it more safe than
> mature C code."*

Y: *"**RiiRing libc is not at all a shortcut to safety.**"*

Reescribir en Rust no compra seguridad por sí solo. **La compra el diseño de tipos de la capa
de arriba.** Eso es la regla 5 (Resource Safety) y es por lo que la regla 8 (el piso primero,
medido y testeado) es la respuesta correcta.

### Bus factor: el mayor riesgo estructural del stack

`rustix`, `linux-raw-sys`, `origin`, `eyra`, `c-ward` y `origin-studio` son **todos de la misma
persona**. `x86_64-unknown-linux-none` tiene un mantenedor. `rustix-uring` tiene uno y está
parado hace más de un año.

Para un contrato de 30 años (regla 6), **esto pesa más que cualquier detalle técnico.**
rustix mitiga parcialmente por estar bajo la Bytecode Alliance y ser dependencia de wasmtime
y Firefox. El resto, no.

### Hueco grande y poco visible

**No hay bindings de DRM/KMS, V4L2, evdev ni ALSA en linux-raw-sys.** Toda la superficie de
gráficos, entrada y audio del kernel está fuera. Dado que Midland quiere motor gráfico y UI
propios, **ese es probablemente el trabajo más grande y menos visible del proyecto.**

---

## 10. Lo que queda por verificar

- [ ] Si `linux-raw-sys/gen` usa `make headers_install` sobre un checkout del kernel (no se pudo acceder al fuente)
- [ ] Si el backend `linux_raw` de rustix soporta s390x (el README no lo lista; una fuente secundaria dice que sí)
- [ ] Medir el arranque real: compilar un binario con `origin` y confirmar `ldd` → *not a dynamic executable*
- [ ] Inventariar con `nm` qué símbolos toca el runtime de Swift con el Static Linux SDK (spike de `01-debconf14-analisis.md` §4.2)

---

## Fuentes

Árbol del kernel: Linux 7.2.0-rc4, commit `3dab139d4`, en `/linux`. Todas las citas
`archivo:línea` son sobre ese árbol.

- [rustix](https://github.com/bytecodealliance/rustix) · [rustix::ioctl](https://docs.rs/rustix/latest/rustix/ioctl/index.html) · [rustix::io_uring](https://docs.rs/rustix/latest/rustix/io_uring/index.html)
- [linux-raw-sys](https://github.com/sunfishcode/linux-raw-sys)
- [origin](https://github.com/sunfishcode/origin) · [Eyra](https://github.com/sunfishcode/eyra) · [origin-studio](https://github.com/sunfishcode/origin-studio)
- [x86_64-unknown-linux-none — rustc book](https://doc.rust-lang.org/nightly/rustc/platform-support/x86_64-unknown-linux-none.html)
- [rust-lang/rfcs#2610 — targets de Linux sin libc](https://github.com/rust-lang/rfcs/issues/2610)
- [bionic — README oficial](https://android.googlesource.com/platform/bionic/+/master/README.md) · [bionic status](https://android.googlesource.com/platform/bionic/+/HEAD/docs/status.md)
- [android2gnulinux](https://github.com/Cloudef/android2gnulinux)
- [Crubit](https://github.com/google/crubit) · [Google/$1M interop](https://thenewstack.io/google-spends-1-million-to-make-rust-c-interoperable/)
- [The problem of safe FFI bindings in Rust — Abubalay](https://www.abubalay.com/blog/2020/08/22/safe-bindings-in-rust)
- [Nolibc — LWN](https://lwn.net/Articles/920158/)
- [musl releases](https://musl.libc.org/releases.html)
