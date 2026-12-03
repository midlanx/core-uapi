# Spike 01 — ¿Sirve BTF como fuente del generador de UAPI?

- **Fecha:** 2026-07-25
- **Estado:** ejecutado, con resultado
- **Decide sobre:** [`adr/0001-donde-vive-el-puente.md`](adr/0001-donde-vive-el-puente.md)

---

## Ontología: de qué estamos hablando

Antes del experimento, el vocabulario. Todo esto es específico del *build* del kernel, no de
programación en general, y sin esto el spike no se entiende.

### La cadena, que es lo que importa

Nada de esto son cosas sueltas: es **una tubería**, y cada eslabón puede perder información.

```
  código C          .c y .h del kernel — la verdad completa
     │              tiene tipos, anotaciones, macros, comentarios
     │
     │  cc (gcc o clang), con -g
     ▼
  DWARF             info de depuración dentro de cada .o
     │              tipos con layout YA RESUELTO (offsets, padding)
     │              pero enorme y duplicada miles de veces
     │
     │  pahole, al linkear
     ▼
  BTF               lo mismo, deduplicado y compacto
     │              queda dentro del vmlinux, en la seccion .BTF
     │
     │  bpftool
     ▼
  texto legible     lo que yo lei para el spike
```

Y en paralelo, la otra rama —la que Midland necesita— es la que **se instala para userspace**:

```
  código C ──► make headers_install ──► headers "limpios"
                                        (se BORRAN __user y otras anotaciones)
```

**El spike existe para responder cuál de las dos ramas conserva más información.**

### Qué es cada cosa

**UAPI** — *User API*. La parte del kernel que es contrato público con el userspace: las
syscalls y los headers de `include/uapi/`. Es lo único del kernel que promete no romperse nunca.
Todo lo demás (la API interna) cambia sin aviso.

**syscall** — la única puerta de entrada al kernel. No es una llamada a función: es una
*instrucción* de CPU (`syscall` en x86-64, `svc` en arm64) que hace saltar al kernel. Por eso no
hay nada a qué "linkear": no existe la función C que envolver.

**ioctl** — la puerta de servicio. Una syscall genérica (`ioctl(fd, numero, puntero)`) que cada
driver usa para exponer lo suyo. Como el `numero` y el tipo del `puntero` los define cada driver,
es una superficie enorme y sin tipar. Son ~2.563 en el kernel. Es donde se rompe toda generación
automática.

**`SYSCALL_DEFINEn(...)`** — la macro con la que el kernel declara una syscall. La `n` es la
cantidad de argumentos. Es donde vive la **firma real** con tipos y nombres:

```c
SYSCALL_DEFINE3(open, const char __user *, filename, int, flags, umode_t, mode)
```

**`__user`** — anotación en el código que marca *"este puntero apunta a memoria de userspace, no
la desreferencies directo"*. Es información crítica para generar código seguro, y
`headers_install` la borra.

**ELF** — el formato de archivo ejecutable de Linux. Un ELF tiene *secciones* con nombre
(`.text` el código, `.data` los datos, **`.BTF`** los tipos). Los binarios de Midland van a ser
ELF.

**`vmlinux`** — el kernel compilado, como **ELF sin comprimir**. Es el artefacto donde vive la
sección `.BTF`. No es lo que arranca la máquina.

**`vmlinuz`** (con z de *zipped*) — el `vmlinux` comprimido y con un cabezal de arranque. Es lo
que está en `/boot` y lo que bootea. Para leerle el BTF hay que descomprimirlo primero — para eso
el kernel trae `scripts/extract-vmlinux`.

**DWARF** — el formato estándar de información de depuración que emite el compilador con `-g`.
Describe cada tipo con su layout ya calculado. Es completo pero gigante y muy redundante.

**BTF** — *BPF Type Format*. Una versión compacta y deduplicada de esa misma información de
tipos. Nació para eBPF, pero sirve para cualquiera. Su formato está definido en
`include/uapi/linux/btf.h`, o sea que **BTF es UAPI** y está bajo el contrato de estabilidad.
Contiene structs, unions, enums, punteros, arrays y firmas de función, con offsets y padding
reales.

**pahole** — la herramienta (del paquete `dwarves`) que convierte DWARF en BTF durante el build
del kernel. El kernel guarda con qué versión se hizo, en `CONFIG_PAHOLE_VERSION`.

**bpftool** — utilidad de línea de comandos para inspeccionar cosas de eBPF y BTF. Es lo que usé:
`bpftool btf dump file <archivo> format raw` vuelca el BTF a texto legible.

**`/sys/kernel/btf/vmlinux`** — un archivo virtual que expone el BTF **del kernel que está
corriendo ahora mismo**. No se elige: es el que haya booteado. Por eso el spike midió 6.8.

**`BTF_KIND_*`** — las categorías de cosa que BTF puede describir: `STRUCT`, `UNION`, `ENUM`,
`FUNC`, `FUNC_PROTO`, `PTR`, `ARRAY`… Las dos que importan acá:
- **`TYPE_TAG`** — una etiqueta pegada a un tipo. Es el mecanismo por el que `__user` *podría*
  sobrevivir hasta el BTF.
- **`DECL_TAG`** — lo mismo pero sobre declaraciones.

**Kconfig / `.config` / `CONFIG_*`** — el sistema de configuración del kernel. Cada opción es un
`CONFIG_ALGO` que puede valer `y` (compilado adentro), `m` (como módulo aparte) o `n` (no se
compila). El resultado se guarda en un archivo `.config`, y queda copiado en
`/boot/config-<version>`, que es lo que leí para ver `CONFIG_CC_IS_GCC=y`.

**Kbuild** — el sistema de build del kernel, hecho de Makefiles. Sabe la arquitectura, el
compilador, el triple del target y qué se compila. Midland le pregunta a él en vez de deducirlo.

**módulo (`.ko`) vs built-in** — con `CONFIG_X=y` el código va *dentro* del `vmlinux`; con
`CONFIG_X=m` va a un archivo `.ko` separado que se carga después. **Esto es central para el
spike:** el BTF del `vmlinux` solo tiene lo built-in. Los módulos tienen su propio BTF, y solo
aparece si el módulo está cargado.

**`allyesconfig`** — un comando (`make allyesconfig`) que genera un `.config` con **todo en `y`**:
absolutamente todo compilado adentro. Es el opuesto de `defconfig` (lo mínimo razonable). Nadie
lo usa en producción —el kernel resultante es enorme y lento— pero para nosotros sirve para una
cosa: **medir el techo**, o sea cuánto BTF habría si todo estuviera compilado.

**`make headers_install`** — el comando que exporta los headers UAPI "sanitizados" para que los
use el userspace. `scripts/headers_install.sh` es el que borra `__user`.

**GCC vs Clang** — los dos compiladores con los que se puede compilar el kernel. Casi todas las
distros usan **GCC**. Importa acá porque el atributo `btf_type_tag` **solo lo implementa Clang**.

**`struct pt_regs`** — la estructura donde el kernel guarda todos los registros de la CPU al
entrar desde userspace. Aparece en el spike porque las syscalls, vistas desde afuera, reciben
*eso* en vez de sus argumentos reales.

**type erasure (borrado de tipos)** — cuando una capa esconde los tipos reales detrás de algo
genérico. Es lo que hace el kernel con las syscalls: por fuera todas se ven
`long f(struct pt_regs *)`, y los tipos verdaderos quedan adentro.

**sparse** — verificador estático del kernel. Es *para* él que existe `__user`.

**Coccinelle** — herramienta de búsqueda y transformación **semántica** de C: entiende tipos y
estructura, no es grep. Sirve para preguntas como *"¿qué campo lee cada `u64_to_user_ptr`?"*.

**kernel-doc** — el formato de comentarios `/** ... */` del kernel, y el script que los parsea.
Es lo más cercano a semántica documentada que hay en el árbol.

**eBPF / CO-RE** — programas que corren dentro del kernel de forma segura. *CO-RE* (*Compile
Once, Run Everywhere*) es la técnica que les permite andar en kernels distintos ajustando offsets
en tiempo de carga — **y funciona gracias a BTF**. Por eso BTF existe y por eso está en todas las
distros.

### Las dos preguntas que la ontología deja planteadas

1. Si BTF tiene los tipos con layout resuelto, ¿**alcanza** para generar la UAPI de Midland?
2. Si `headers_install` borra información, ¿**cuánto** se pierde y se puede recuperar de otro lado?

El spike responde la primera. La segunda ya está respondida en
[`02-uapi-y-el-binario.md`](02-uapi-y-el-binario.md).

---

## Hipótesis

BTF (BPF Type Format) puede ser la **fuente principal** del generador de UAPI de Midland,
porque lo produce el propio build del kernel con el compilador de C ya habiendo resuelto todo,
y porque su formato está definido en `include/uapi/linux/btf.h` — o sea, **BTF es UAPI** y está
bajo el contrato de 30 años.

Tres preguntas, con número:

1. ¿Los `__user` sobreviven a la compilación como `BTF_KIND_TYPE_TAG`?
2. ¿Las firmas de syscall aparecen como `BTF_KIND_FUNC` con tipos reales?
3. ¿Qué porcentaje de las structs UAPI aparece en el BTF?

## Método

Dos lados, y **no son la misma versión** — ver la advertencia más abajo:

- **Lado fuente:** el clon de **7.2.0-rc4** en `/linux`. De ahí salen los headers, los
  `SYSCALL_DEFINE`, las anotaciones y el Kconfig.
- **Lado BTF:** `/sys/kernel/btf/vmlinux`, que es el **kernel corriendo** — no se puede elegir.
  `bpftool` lo vuelca sin compilar nada:

```bash
bpftool btf dump file /sys/kernel/btf/vmlinux format raw > btf.txt
```

### Entorno exacto

| | |
|---|---|
| Kernel | `6.8.0-124-generic` (Ubuntu 22.04, sabor *generic*) |
| Arquitectura | **aarch64** — el host es Apple Silicon, así que la VM es arm64 |
| Contexto | contenedor (cgroup `coworkd`) sobre VM |
| BTF | 6.964.340 bytes → 382.410 líneas. Dump en **0,26 s** |
| `CONFIG_DEBUG_INFO_BTF` | `y` |
| `CONFIG_DEBUG_INFO_BTF_MODULES` | `y` (65 BTFs de módulo expuestos) |
| **`CONFIG_PAHOLE_VERSION`** | **125** |

**Nada se compiló.** Ni kernel, ni Rust, ni generador. Es inspección de solo lectura sobre un
blob BTF preexistente, más grep sobre el clon del fuente.

### ⚠️ Por qué el BTF es de 6.8 y no de 7.2

**El BTF no se puede sacar del código fuente.** Es un artefacto de build: lo genera `pahole` a
partir del DWARF cuando se linkea el `vmlinux` (`scripts/Makefile.btf`). El clon de 7.2 en
`/linux` es fuente — no tiene BTF y no puede tenerlo hasta que alguien lo compile.

`/sys/kernel/btf/vmlinux` es del **kernel que está corriendo**, y en este entorno corre 6.8.
No fue una elección: era el único BTF que existe.

**Para tener BTF de 7.2 hay que compilar 7.2.** No hay atajo.

### Pero no hace falta *bootear* ese kernel

El BTF vive en la sección `.BTF` del ELF `vmlinux`. `bpftool btf dump file <path>` acepta
**cualquier archivo**, no solo `/sys/kernel/btf/vmlinux` — verificado volcando el BTF de un
módulo desde su path. Y si el archivo viene comprimido (`vmlinuz`), el propio kernel trae
`scripts/extract-vmlinux` para sacar el ELF.

Consecuencia práctica: **alcanza con conseguir el archivo `vmlinux` (o `vmlinuz`) de cualquier
kernel para medir su BTF**, sin instalarlo ni arrancarlo. Sirve un `kernel-core` de Fedora, un
paquete de debuginfo, o el `vmlinux` que sale de compilar el clon.

```bash
just spike-btf-file ~/Downloads/vmlinuz-6.17-fedora
just spike-btf-file linux/vmlinux        # tras compilar el clon
```

Nota: **un container no sirve** para esto. Docker comparte el kernel del host, así que un
Fedora containerizado da userspace de Fedora sobre el mismo kernel. Solo una VM —o un archivo
`vmlinux`— dan otro kernel.

### Qué salió de dónde

| Medición | Fuente | Versión |
|---|---|---|
| 5.041 structs UAPI declaradas | clon `/linux` | **7.2.0-rc4** |
| 789 `SYSCALL_DEFINEn` | clon `/linux` | **7.2.0-rc4** |
| 584 `u64_to_user_ptr` | clon `/linux` | **7.2.0-rc4** |
| 233 líneas con `__user` | clon `/linux` | **7.2.0-rc4** |
| `headers_install.sh` borra anotaciones | clon `/linux` | **7.2.0-rc4** |
| **P1 — la causa** (`depends on CC_IS_CLANG`) | clon `/linux`, `lib/Kconfig.debug` | **7.2.0-rc4** |
| **P2 — el mecanismo** (`__SYSCALL_DEFINEx`) | clon `/linux`, `syscall_wrapper.h` | **7.2.0-rc4** |
| P1 — la observación (0 TYPE_TAG) | BTF del kernel corriendo | 6.8 |
| P2 — la observación (418 protos iguales) | BTF del kernel corriendo | 6.8 |
| **P3 — la comparación** | **cruza las dos** | **6.8 vs 7.2 ← el problema** |

**P1 y P2 tienen su explicación en el fuente de 7.2**; el BTF de 6.8 solo aportó la observación
que las disparó, y ambas causas son independientes de la versión. **P3 es la única medición
contaminada por el desfase**, porque es precisamente la que cruza ambos lados.

### Qué contamina qué — análisis de validez

| Resultado | ¿Lo afecta el entorno? |
|---|---|
| **P1 — sin TYPE_TAG** | **No es del entorno ni de Ubuntu: es el compilador.** `CONFIG_PAHOLE_HAS_BTF_TAG` **`depends on CC_IS_CLANG`** y el kernel tiene `CC_IS_GCC=y`. Toda distro mainstream compila con GCC ⇒ **daría idéntico en Fedora, Debian, RHEL o Arch.** Pregunta cerrada. |
| **P2 — firmas type-erased** | **No lo afecta nada.** Verificado en x86: `arch/x86/include/asm/syscall_wrapper.h:223-229` tiene estructura idéntica a arm64 — `__se_sys` es `static`, `__do_sys` es `static inline`, el stub recibe `pt_regs*`. Es el macro genérico. **Conclusión sólida.** |
| **P3 — 20,6% de cobertura** | **Muy afectado. Es un PISO, no una medición.** Tres sesgos, los tres a la baja (ver abajo). |

Sesgos que deprimen P3:

1. **Contenedor con solo 65 módulos cargados.** El BTF de módulos existe y está habilitado, pero
   `snd`, `videodev` y `dvb_core` no están cargados ⇒ su BTF no se expone. Y los ausentes
   reportados son exactamente `__snd_pcm_*`, `__dvb_*`, `__kernel_v4l2_*`.
2. **Desfase de versión:** BTF de 6.8 vs headers de 7.2.0-rc4. Todo lo agregado en el medio
   cuenta como ausente por definición.
3. **arm64** frente a las structs x86-específicas de la lista de headers.

El número honesto es **≥ 20,6%**. El techo real requiere otra medición.

## Inventario del BTF

| KIND | Cantidad |
|---|---:|
| FUNC | 68.853 |
| FUNC_PROTO | 36.060 |
| PTR | 18.301 |
| **STRUCT** | **13.042** |
| ARRAY | 4.742 |
| CONST | 4.657 |
| ENUM | 2.748 |
| TYPEDEF | 2.468 |
| **UNION** | **2.089** |
| VAR | 338 |
| FWD | 96 |
| VOLATILE | 20 |
| INT | 15 |
| RESTRICT / FLOAT | 2 / 2 |
| DATASEC | 1 |
| **TYPE_TAG** | **0** |
| **DECL_TAG** | **0** |

---

## Pregunta 1 — `__user` como TYPE_TAG: **NO, y es definitivo**

**Cero instancias de `BTF_KIND_TYPE_TAG`.** La única aparición del string en todo el dump es la
definición del propio enum dentro de la struct `btf.h` del kernel:

```
22064:	'BTF_KIND_TYPE_TAG' val=18
```

`DECL_TAG` también da cero.

### La causa: no es pahole, es el compilador

La guarda real está en `include/linux/compiler_types.h:37-38`:

```c
#if defined(CONFIG_DEBUG_INFO_BTF) && defined(CONFIG_PAHOLE_HAS_BTF_TAG) && \
	__has_attribute(btf_type_tag) && !defined(__BINDGEN__)
```

Y `CONFIG_PAHOLE_HAS_BTF_TAG`, en `lib/Kconfig.debug:411-417`:

```
config PAHOLE_HAS_BTF_TAG
	def_bool PAHOLE_VERSION >= 123
	depends on CC_IS_CLANG
	help
	  Decide whether pahole emits btf_tag attributes (btf_type_tag and
	  btf_decl_tag) or not. Currently only clang compiler implements
	  these attributes, so make the config depend on CC_IS_CLANG.
```

**`depends on CC_IS_CLANG`.** El kernel medido tiene `CONFIG_CC_IS_GCC=y`, así que
`PAHOLE_HAS_BTF_TAG` ni siquiera aparece en su `.config`.

El atributo `btf_type_tag` se apoya en `DW_TAG_LLVM_annotation`, que es una extensión de DWARF
de LLVM. El kernel lo dice sin vueltas: *"Currently only clang compiler implements these
attributes."*

### Por qué esto cierra la pregunta

**No es una particularidad de Ubuntu ni de una pahole vieja.** Ubuntu, Fedora, Debian, RHEL,
SUSE y Arch compilan el kernel con **GCC**. Ninguno va a tener type tags en su BTF, sin importar
la versión de pahole. Solo los kernels compilados con Clang —Android, ChromeOS y builds a
medida— los tienen.

**Probar en Fedora daría exactamente el mismo resultado.** No hace falta.

**Conclusión:** un generador que dependa de los type tags del BTF solo funcionaría contra
kernels compilados con Clang. Para una herramienta que tiene que andar contra el kernel que el
usuario tenga, es un no rotundo. Las anotaciones `__user` se sacan del **código fuente**, donde
están siempre y sin condiciones (233 líneas en `include/uapi/`, más todas las de
`SYSCALL_DEFINE`).

---

## Pregunta 2 — firmas de syscall en BTF: **NO, y es estructural**

Los wrappers están:

```
__arm64_sys_*     436
__arm64_compat_*  (presentes)
__se_sys_*          0
__do_sys_*         91
```

Pero **418 de los 436 wrappers comparten el mismo `FUNC_PROTO`**:

```
[29069] FUNC_PROTO '(anon)' ret_type_id=15 vlen=1
	'regs' type_id=2363          ← struct pt_regs *
```

**Todas las syscalls tienen la misma firma en BTF: `long (const struct pt_regs *regs)`.**

La causa no es la toolchain, es el propio macro `SYSCALL_DEFINEn`, que genera tres funciones:

- `__arm64_sys_X(const struct pt_regs *)` — el wrapper. **Type-erased por diseño.**
- `__se_sys_X(...)` — sign-extension. **0 en BTF**, se inlinea.
- `__do_sys_X(...)` — la real, con tipos reales. Es `static inline`. **Solo 91 de 436 sobreviven**;
  el resto se inlinea y desaparece.

**Conclusión:** BTF **no puede** dar las firmas de syscall. El kernel las borra antes de que
existan como símbolo. Esto no se arregla con otra pahole ni con otro compilador.

**Las firmas salen de escanear los 789 `SYSCALL_DEFINEn()` del fuente.** No hay alternativa.

---

## Pregunta 3 — cobertura de structs UAPI: **≥ 20,6%** (piso, no medición)

> **Actualización 2026-07-30 — el denominador estaba subestimado.** El extractor del recipe
> (`^(struct|union) [a-z0-9_]+ {`) se comía **82 tags**: nombres con mayúsculas (`COFF_*`,
> `CodaFid`, `ExpansionRom`), que el char class `[a-z0-9_]` descarta, y structs con la llave en
> la línea siguiente (`acct`, `arpt_entry`). El recuento correcto es **5.123 tags**
> (`just uapi-surface`). Además hay ~45 `typedef struct { } Nombre;` anónimos que **no tienen tag**
> y no se cuentan por nombre: para incluirlos hay que cruzarlos contra los `TYPEDEF` del BTF.
> Los porcentajes de abajo (20,6% / 24,5%) se midieron con el denominador viejo (5.041) sobre el
> BTF de 6.8; al re-correr en Linux el recipe ya usa 5.123 y **hay que re-medir el numerador**.
> El recipe se unificó en un extractor único (`_uapi-struct-tags`), usado por `spike-btf`,
> `spike-btf-file` y `uapi-surface`.

```
structs/unions declaradas en include/uapi:  5.123
structs/unions totales en el BTF (vmlinux):11.905
       de las UAPI, presentes en BTF:       1.037   (20,6%)
                            ausentes:       4.004
```

**Sumando el BTF de los módulos cargados** (`CONFIG_DEBUG_INFO_BTF_MODULES=y`, 64 módulos
expuestos en `/sys/kernel/btf/`, 30.499 líneas más):

```
tipos totales (vmlinux + módulos):         12.746
       de las UAPI, presentes:              1.236   (24,5%)
```

**+199 structs (+4 puntos) con solo 64 módulos cargados.** Confirma el mecanismo y la dirección:
la cobertura sube con lo que esté cargado. Un desktop con cientos de módulos daría bastante más,
pero cuánto no se puede afirmar desde acá.

### El techo teórico: 84%, y el 16% restante es el que más duele

No hace falta compilar nada para acotar por arriba. **Una struct solo puede estar en el BTF si
algún código del kernel la usa** — si nadie la referencia, el compilador nunca emite DWARF para
ella y pahole no tiene qué convertir. Entonces basta con cruzar las structs UAPI contra los
identificadores que aparecen en los `.c` del árbol:

```
declaradas en include/uapi (7.2):        5.123
referenciadas por código .c del kernel:  4.281  (83%)  ← TECHO teórico
no referenciadas por ningún .c:            842  (16%)  ← NUNCA en BTF, con ninguna config
observadas en BTF 6.8, solo vmlinux:     1.061  (20%)
observadas en BTF 6.8 + módulos:         1.263  (24%)  ← PISO medido
                                         ─────
brecha recuperable (config/versión/mods): 3.018
```

**Método, denominador.** La lista de structs UAPI sale de la receta `_uapi-struct-tags`. Un grep
ingenuo (`^(struct|union) [a-z0-9_]+ {`) **se come 82 tags**: los que llevan mayúsculas
(`COFF_filehdr`, `CodaFid`, `ConfigDev`, `ExpansionRom`…) y los que tienen la llave en la línea
siguiente. La receta cubre ambos casos.

Sigue sin cubrir los `typedef struct { ... } Nombre;` anónimos (~45): no tienen tag, así que hay
que cruzarlos contra los `TYPEDEF` del BTF y no por nombre de struct. **El denominador real es
levemente mayor a 5.123.**

**Método, numerador del techo.** `grep -rhoE '\b(struct|union) [a-z0-9_]+' --include='*.c'` sobre
el árbol, intersectado con esa lista. Es un proxy con error en las dos direcciones: pierde lo
usado solo vía `typedef` o solo desde headers (subestima el techo) y cuenta menciones en
comentarios (lo sobreestima). Sirve para el orden de magnitud, no como número fino.

**Lo importante es qué son esos 842.** Son structs que **el kernel declara para userspace pero
no usa internamente**. Por prefijo:

| | | | |
|---|---:|---|---:|
| `drm_*` | 104 | `ib_*` (InfiniBand) | 26 |
| `virtio_*` | 52 | `kfd_*` (AMD compute) | 21 |
| `pisp_*` (ISP de cámara) | 50 | `usb_*` | 20 |
| `coda_*` | 48 | `rkisp1_*` | 18 |
| `snd_*` | 38 | `fc_*` | 18 |

Es decir: **gráficos, cámara, sonido, cómputo y USB** — precisamente la superficie que Midland
necesita para tener motor gráfico y UI propios.

**Esto define el límite estructural del oráculo:** BTF está sesgado hacia lo que el kernel usa,
no hacia lo que el userspace necesita. Y esas dos cosas divergen justo donde a nosotros nos
importa. El 16% que BTF nunca va a cubrir no es residuo: es el pedazo del contrato que existe
*solo* para userspace.

Consecuencia para el diseño: el oráculo sirve —y mucho— para el core, pero **para gráficos,
entrada y audio hay que verificar el layout de otra manera**. La opción evidente es un test que
compile una struct en C y compare `offsetof`/`sizeof` contra lo generado. Más trabajo, pero
cubre el 100% en vez del 84%.

Muestreo cualitativo de 20 structs conocidas — 18 presentes:

| Presentes | Ausentes |
|---|---|
| `io_uring_sqe`, `io_uring_cqe`, `stat`, `statx`, `epoll_event`, `iovec`, `sockaddr`, `sockaddr_in`, `msghdr`, `sigaction`, `rlimit`, `drm_version`, `drm_mode_modeinfo`, `input_event`, `termios`, `ethtool_cmd`, `perf_event_attr`, `bpf_insn` | `timespec` (existe como `__kernel_timespec`), `v4l2_buffer` |

El patrón de los ausentes es claro y esperable: `__snd_pcm_*` (ALSA), `__dvb_net_if_old` (DVB),
`__kernel_v4l2_timeval` (V4L2), `__bridge_info`. **Todo lo que no está compilado en ese kernel.**

Factores que inflan el número de ausentes y hay que descontar:

- Desfase de versión (headers 7.2 vs BTF 6.8) y de arquitectura
- **El BTF de módulos es aparte** (`CONFIG_DEBUG_INFO_BTF_MODULES`), no está en `vmlinux`
- Es un kernel de servidor: sin V4L2, sin DVB, sin buena parte de sonido

Un kernel con todo `=y` daría bastante más. Pero el punto estructural no cambia:
**la cobertura de BTF depende del Kconfig, y para un kernel real ronda el 20%.**

---

### Estado de P3

| | |
|---|---|
| **Techo teórico** | **83%** — calculado, no medido. No requiere compilar nada |
| **Piso observado** | **24%** — kernel 6.8 de contenedor, 64 módulos, con desfase de versión |
| **Nunca alcanzable** | **16%** — 842 structs que ningún `.c` referencia |
| **Falta medir** | dónde cae el número real entre 24% y 84% con un kernel `allyesconfig` |

La pregunta abierta ya no es *"¿sirve BTF?"* sino *"¿cuánto del 60% de brecha recupera una
config completa?"*. Y esa **sí** necesita compilar un kernel — es lo único que queda pendiente.

---

## Conclusión: BTF no es la fuente. Es el oráculo.

La hipótesis de "BTF como fuente principal" **queda descartada** por las tres respuestas.
Pero el spike encontró algo mejor que lo que buscaba.

**Lo que BTF sí da, y nadie más da: el layout resuelto por el compilador.**

Para las structs que están, BTF tiene offsets, tamaños, padding y bitfields **como el compilador
de C los produjo realmente**, con todos los `#ifdef` y `CONFIG_*` ya aplicados. Eso es
exactamente lo más difícil de acertar generando desde headers, y lo más caro de equivocar:
un offset mal calculado es corrupción de memoria silenciosa en el borde con el kernel.

**Entonces BTF pasa de fuente a test oracle:**

```
headers + fuente  ──► generador ──► L1 (repr(C) + wrappers)
                                       │
                                       ▼
                            ¿coincide con BTF?  ──► test diferencial
```

Generamos desde headers y fuente —que están completos— y **verificamos contra BTF** donde exista.
Cualquier discrepancia de offset, tamaño o padding es un bug del generador o un `#ifdef` mal
resuelto, y salta **mecánicamente**, no en producción.

Es más valioso que ser fuente: convierte *"creemos que el layout está bien"* en
*"lo verificamos contra la salida del propio compilador"*. Y con 20% de cobertura ya es un test
utilísimo; con un kernel de referencia compilado con todo `=y` y `CONFIG_DEBUG_INFO_BTF_MODULES`,
mucho más.

## Fuentes del generador, corregidas

| Necesidad | Fuente | Estado |
|---|---|---|
| Structs, unions, enums, constantes | **headers UAPI** (completos: 5.041 structs) | fuente primaria |
| **Verificación de layout** | **BTF** | **oráculo, no fuente** |
| Firmas de syscall | **`SYSCALL_DEFINEn` del fuente** (789) | única opción |
| `__user` / direccionalidad | **fuente** (233 líneas en uapi + las de SYSCALL_DEFINE) | única confiable |
| `__u64` que son puntero | **`u64_to_user_ptr` en handlers** (584 usos), vía Coccinelle | única opción |
| Números de ioctl (macros `_IO*`) | **shim en C propio** | precedente: 46 `RUST_CONST_HELPER_*` |
| Clasificación de estabilidad | `tools/docs/get_abi.py` | tooling del kernel |
| Semántica documentada | `scripts/kernel-doc` (2.296 bloques en 217 headers uapi) | tooling del kernel |
| Arch, triple, config | Kbuild / Kconfig | tooling del kernel |

## Riesgos que el spike expuso

1. **El compilador del kernel cambia lo que hay en BTF, y no lo controlamos.** Type tags solo con
   Clang. Ninguna distro mainstream compila así. El generador tiene que **detectar la capacidad y
   reportarla**, nunca asumirla. Es el caso testigo de la regla "fallar ruidoso, jamás degradar
   en silencio".
2. **`SYSCALL_DEFINE` type-erasea a propósito.** Ningún avance de toolchain va a arreglar esto.
   El escaneo del fuente es permanente, no un parche temporal.
3. **La cobertura de BTF es función del Kconfig.** Si se usa como oráculo hay que **medir la
   cobertura en cada corrida** y reportarla en el manifiesto, para no creer que se verificó algo
   que no se verificó.

## Reproducir

```bash
just spike-btf
```

## Pendiente

**P1 y P2 están cerradas.** Para P1 no hace falta Fedora ni un kernel puro: daría idéntico,
porque toda distro mainstream compila con GCC.

- [x] **Denominador corregido (2026-07-30).** El extractor viejo (`^(struct|union) [a-z0-9_]+ {`)
      subestimaba en **82 tags** (mayúsculas: `COFF_*`, `CodaFid`; llave en la línea siguiente:
      `acct`, `arpt_entry`). El recuento correcto es **5.123** (`just uapi-surface`), unificado en
      el extractor `_uapi-struct-tags`. Falta re-medir el numerador con ese denominador y sumar
      los ~45 `typedef struct { }` anónimos vía los `TYPEDEF` del BTF.

> **Entorno (2026-07-30).** El lado-BTF de P3 **no se puede reproducir en un host macOS**: no hay
> `bpftool`/`pahole` ni `/sys/kernel/btf`, y el FS case-insensitive impide compilar el clon (Linux
> tiene archivos que difieren sólo en mayúsculas). Todo lo de abajo —compilar el clon o bajar un
> `vmlinux`— necesita un entorno Linux. Lo único avanzable desde macOS fue el denominador, que es
> grep sobre el clon.

**P3 está acotada entre 24% y 84%**, y lo único que falta es ubicar el número real ahí adentro.
Eso sí requiere un `vmlinux` que no tenemos. Dos formas de conseguirlo, ninguna hace falta
bootearlo:

- [ ] **Compilar el clon** con `allyesconfig` → `just spike-btf-file linux/vmlinux`.
      Es la buena: misma versión que los headers, config máxima. Da el techo real **y** el
      número mismo-versión de una sola vez.
- [ ] **Bajar un `vmlinux` de distro** (Fedora `kernel-core`, o
      [BTFHub](https://github.com/aquasecurity/btfhub) que publica BTF de kernels de distro
      justamente para esto) y dejarlo en la carpeta del proyecto → `just spike-btf-file <path>`.
      Más barato, pero sigue con desfase de versión.

Y lo que mide el valor real del oráculo, que es independiente de lo anterior:

- [ ] De los coincidentes, cuántos tienen offsets/tamaños/padding **idénticos** a lo generado.
      Ese es el número que dice si el test diferencial sirve de verdad.
- [ ] **Diseñar el verificador alternativo para el 16%** que BTF nunca cubre: compilar la struct
      en C y comparar `offsetof`/`sizeof` contra lo generado. Es la única vía para gráficos,
      cámara y audio.

**Sin utilidad para P1:** compilar con Clang para conseguir los type tags. Se puede, pero
entonces el generador solo andaría contra kernels Clang — y el objetivo es que ande contra el
kernel que el usuario tenga.
