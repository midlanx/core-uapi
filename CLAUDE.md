# midland2/core/uapi

**`midland-uapi`**, la UAPI del kernel en Rust: syscalls, ioctls, constantes y layouts, `no_std` y sin libc.
Este repo tiene **el generador** (`extractor/`: C23 con libclang, que emite un IR en JSON; `backend/`: Rust, que escribe el crate), los
manifiestos y el kernel fijado como submódulo (`linux`, del que el generador lee los headers). **El crate generado
no se versiona** (William, 2026-12-02): lo genera Meson (`meson compile -C build`) en `build/midland-uapi` y lo publica
el CI en el Package Registry de GitLab. Es el piso del grafo de core: `uapi ← kernel ← alloc ← rt`.

Este repo es el dueño de **todos los manifiestos**:
- la base es `manifest/base.manifest`;
- cada feature es `manifest/features/<nombre>.manifest`. Hoy son `audio`, `senales` (motor de ui) y
  `wayland` (cliente del compositor).

El crate generado las trae todas, apagadas por omisión. Cada consumidor prende las suyas en su Cargo.toml.
`frameworks/audio` todavía genera su propio midland-uapi con su copia del manifiesto de audio: está pendiente
que pase a usar este con `features = ["audio"]`.

**Por qué publicado y no en un `build.rs`** (PoC de estructura §2, medido): con el paquete publicado, el
consumidor no necesita el kernel, libclang ni el generador; un `build.rs` pediría en cada máquina y en cada `target/` el kernel (1.8 GB de checkout), libclang, flex y
  unos 105 s.

## El árbol ~/midland2 y cómo se usan los repos entre sí

Core se partió el 2026-12-01 en cinco repos (RFC 0007 §4 J; William: "hagalo ahora"), con la historia de sus
archivos: `core/uapi`, `core/kernel`, `core/alloc`, `core/rt` y `core/libc`. Los docs de todo Midland (RFC 0001
y sus anexos, RFC 0007, ADR 0001) están en [platform/docs](https://gitlab.com/midland2/platform/docs).

**El árbol local** es `~/midland2`, con las mismas rutas que el grupo `midland2` de GitLab. Cada repo es un
clon normal en `feat/poc`, no un worktree:

```
~/midland2/core/{uapi,kernel,alloc,rt,libc}
~/midland2/frameworks/{ui,video,audio}
~/midland2/platform/{compositor,devtools,docs}
~/midland2/apps/{reloj,calculadora}   ~/midland2/apps/mousike/macos
~/midland2/.cargo/config.toml          el [patch] local de todo el árbol
```

Para armarlo: `git clone -b feat/poc https://gitlab.com/midland2/<ruta>.git ~/midland2/<ruta>` por repo. El
`.cargo/config.toml` del árbol se copia del CLAUDE.md de `frameworks/ui`.

**Las dependencias son de Rust, por Cargo, y nunca por submódulo:**
- El grafo es `uapi ← kernel ← alloc ← rt` (RFC 0007 §2).
- Se declaran por git, con
  `midland-kernel = { git = "https://gitlab.com/midland2/core/kernel.git", branch = "feat/poc" }`. Cuando haya
  versiones, por tag.
- **En el árbol, Cargo usa la carpeta.** `~/midland2/.cargo/config.toml` tiene un
  `[patch."https://gitlab.com/midland2/…"]` por repo, que apunta a `~/midland2/<ruta>`. Cargo busca la config
  subiendo desde el directorio donde corre, así que vale para todo el árbol. Editar core y verlo en un
  consumidor no pide ningún commit.
- **El `Cargo.lock` que se commitea es el de GitLab.** Mientras el `[patch]` está puesto, Cargo le borra las
  líneas `source` de los crates parchados. No se commitea así: se regenera con `cargo -Z unstable-options -C / generate-lockfile
  --manifest-path <repo>/Cargo.toml`, fuera del árbol.
- Cada repo patchea en su raíz su propia URL a `.`. Así, si una prueba trae `midland-rt` por git, sigue usando
  el `midland-kernel` de este clon y no hay dos copias.

**Lo compilado** se toma por la ruta del árbol, sin copias:
- de `core/libc` (el sysroot con LLVM libc, libc++ y los headers del kernel; `libmidland-c`; el runtime de
  Swift), en `~/midland2/core/libc/build/`;
- de `frameworks/video` (radv).

Publicarlo en el Package Registry de GitLab por CI es la fase siguiente (pendiente); el flujo es el de
"Cómo se trabaja el repo: GitLab Flow", abajo.

**El toolchain y el target** son copias en cada repo: `rust-toolchain.toml` y
`targets/x86_64-unknown-linux-midland.json`. La fuente es `core/uapi` (`targets/` y `rust-toolchain.toml` de la raíz).

**Los submódulos que quedan** son externos y sólo los tiene el repo que los usa: `linux` en `core/uapi`,
`llvm-project` en `core/libc` y `mesa` en `frameworks/video`. Llevan `update = none`, para que Cargo y
SwiftPM no los bajen en cada consumidor; se bajan con `git submodule update --init --checkout --depth 1 <ruta>`.

## Comandos

Sin justfile: cada cosa con su herramienta (William, 2026-12-02: "quiero que just .. no remplace cargo .. meson..
y los manejadores de paquetes").

```bash
git submodule update --init --checkout --depth 1 linux   # el kernel fijado (el submódulo tiene update = none)
CC=clang meson setup build                               # una vez
meson compile -C build                                   # el crate: build/midland-uapi
meson test -C build                                      # las pruebas (abajo)
```

**Cómo genera Meson el crate** (`meson.build` y `kernel/meson.build`), cada paso con la herramienta propia:
1. kbuild (`make`) configura el kernel fijado fuera del árbol (allyesconfig con `kernel.config` encima, en
   `build/kernel`) y compila sólo los `.c` que nombran los manifiestos; su script `gen_compile_commands.py` da las
   banderas reales y `syscalltbl.sh` la tabla de syscalls.
2. El extractor (`extractor/`, C23 con libclang) lee el kernel con clang y escribe un IR por manifiesto.
3. cargo compila el backend (`backend/`, Rust); `midland-uapi-merge` junta las features con la base y
   `midland-uapi-rust` escribe el crate, con `disponible.rs` desde `manifest/disponibilidad.tsv`.

**Las pruebas** (`meson test -C build`):
- `hello`: un binario `no_std` que usa sólo el crate generado (fd con dueño, Drop cierra, errno tipado); y
  `hello: usar un fd cerrado no compila` (E0382).
- `disponible`: el @available (las pruebas de disponibilidad y sus alternativas) en el kernel de la máquina y en uno
  viejo simulado con seccomp.
- `clang: <vista>`: cada constante e ioctl del crate contra lo que da clang con la macro de C, en la base y en cada
  feature. Corre sobre el kernel solo: el lado C con nolibc (`linux/tools/include/nolibc`) y los headers de
  `headers_install`, el lado Rust con el crate; ninguno pide libc.
- `backend`: `cargo test` del generador.
- `extractor-unit` y `extractor-integracion` (suites; corren también sin el kernel, con `-Dextraer=disabled`): ver
  "El extractor y sus pruebas", abajo.
- `sin libc: <paquete>`: `cargo deny check bans` con `deny.toml` (ninguna libc en el código de Rust, ni transitiva).

cargo corre con `-C /` en todos los pasos: uapi no depende de ningún otro repo de midland2, y así no ve el `[patch]`
del árbol `~/midland2` (apunta al crate que esto mismo genera).

**midland-uapi no se versiona** (William, 2026-12-02: el repo tiene el generador y el manifiesto; lo generado lo
produce el CI y lo publica en el Package Registry). Un cambio del manifiesto, del kernel o del generador se commitea
solo, con `meson test` en verde. En el árbol `~/midland2`, el `[patch]` de `.cargo/config.toml` apunta a
`core/uapi/build/midland-uapi`.

## El extractor y sus pruebas

El extractor (`extractor/src/`) separa la lógica pura de los adaptadores de libclang:
- **Puro, sin `clang-c/Index.h`** (la biblioteca `extractor-puro`): `cexpr` (el evaluador de enteros de C: valores
  LP64, literales, expansión de macros, parser), `defs` (constante, ioctl o macro salteada), `an_model` (el modelo
  del análisis, los sumideros y el punto fijo), `syscall` (la tabla, `skip_arg`, `direction`), `manifest`, `tdesc`
  y `json`. Devuelven el error con su mensaje; sólo `main()` muere.
- **Adaptadores** (`extractor-adaptador`): `macros.c` llena las dos interfaces de `cexpr.h` (la tabla de macros y el
  resolvedor de tipos) desde el TU, `analysis.c` arma el modelo desde los cuerpos, `sysfind.c` encuentra
  `__do_sys_*` y `types.c` pasa `CXType` a descriptor.

Las pruebas (`extractor/tests/`, C23 sin framework, salida TAP):
- `meson test -C build --suite extractor-unit`: una unidad pura por ejecutable, sin libclang, sin archivos ni
  procesos (fmemopen, open_memstream); valores esperados del estándar de C. ASan y UBSan.
- `meson test -C build --suite extractor-integracion`: libclang sobre C escrito en la prueba (unsaved files) para
  los adaptadores, y el binario sin argumentos.
- Formato y lint: `ninja -C build clang-format` / `clang-format-check` y `ninja -C build clang-tidy` (`.clang-format`,
  `.clang-tidy`; los `-include` los limitan a `extractor/`). **La versión que vale es la del CI (LLVM 19)**: el
  clang-format 23 de Fedora alinea distinto las listas entre llaves y el clang-tidy 23 trae chequeos que acá no se
  piden. Para formatear igual que el CI: `podman run --rm -v $PWD:/src:Z docker.io/library/rust:1.98.1-slim-trixie`
  con `clang-format-19`.

## Reglas duras

1. **Sin glibc.** No es "sin libc": Mesa, libc++ y el runtime de Swift necesitan una, y la traemos
   nosotros. Base: LLVM libc; lo que falta, en C23 propio (`libc/`). No musl, no Alpine.
   [ADR 0002](https://gitlab.com/midland2/core/libc/-/blob/feat/poc/docs/adr/0002-la-libc-de-midland-ui.md), en core/libc.
2. **Nada de GNU en la pila de runtime.** C++ es libc++/libc++abi/libunwind de LLVM, nunca libstdc++
   ni libgcc_s. Se enlaza con `lld`, nunca con `ld.bfd`.
3. **De la máquina, sólo el kernel.** Ninguna librería ni archivo de datos de la distro. Todo lo
   ajeno (kernel, LLVM, Mesa) se compila desde el fuente, fijado a un commit.
4. **Pasarle los problemas al kernel.** Sincronización sobre `futex`, eventos con `eventfd`,
   memoria con `memfd`; no capas propias que reimplementen lo que el kernel ya resuelve.
5. **Fallar ruidoso.** Nada de stubs que reporten éxito sin hacer nada (el `dladdr` de LLVM libc
   hacía eso). Un test que no puede correr en el entorno sale con 77 (SKIP), nunca como OK.
6. **No rehacer lo que existe.** LLVM libc, Mesa y libc++ se usan; se reemplazan piezas de a una y
   sólo con una suite de tests que lo cubra.
7. **Lenguajes:** Rust, C23 y C++23/26 donde ayude. Swift para la UI.
8. **El piso primero.** Medido, testeado, con pruebas contra el kernel real.

**Reglas de William de esta fase** ([RFC 0001](https://gitlab.com/midland2/platform/docs/-/blob/feat/poc/docs/rfc/0001-la-arquitectura-de-midland-ui.md) §1, §3 y §10, en platform/docs; las citas están ahí):

- **RFC antes de ADR.** Toda pregunta de arquitectura se escribe primero en un RFC (`docs/rfc/`), con
  opciones, pros, contras y lo medido. Un ADR sólo registra lo que William decidió en el RFC, con su
  cita. Lo que no está en el RFC 0001 §3 no está decidido, aunque un doc lo dé por hecho.
- **Midland cumple la UAPI del kernel, no POSIX.** El código de Midland (Rust) habla con el kernel por
  `midland-uapi` y `midland-kernel`, con las primitivas modernas (`futex_waitv`, `rseq`, `io_uring`,
  `pidfd`, `clone3`, `memfd` sellado…). La libc es una isla para Mesa, libc++ y el runtime de Swift, y
  se usa lo mínimo posible.
- **midland-libc parchea LLVM libc cuando es la mejor ingeniería** (William, 2026-12-01: "USAMOS MIDLAND-libc que
  es el mecanismo que ya tenemos.!!!!!! para parchar la libc!!!!! usando la mejor solucion de ingenieria"; "parchar..
  o hacer un PR no es de ingenieria.!!! es de burocracia opensource"). Lo que falla se arregla con una pieza propia
  (sobre `midland-kernel` o en C23) o con un parche numerado en `libc/patches/llvm/`, que `just llvm-libc` aplica
  sobre una copia del fuente fijado (`build/llvm-libc-src`). Cada parche entra con una prueba que falla sin él. No se
  manda nada a LLVM.
- **Los criterios son hipótesis de exploración, no leyes.** Cada PoC prueba las opciones y también los
  criterios; si uno cuesta demasiado, se dice con el número.
- **El foco es el framework.** Nadie toma decisiones del userspace fuera del framework (procesos
  aparte, aislamiento, varias apps) mientras dure esta fase.

## Docs

- `docs/02-uapi-y-el-binario.md`: la superficie de la UAPI, medida.
- `docs/03-spike-btf.md`: si BTF sirve como fuente del generador.
- `docs/06-poc-generador.md` y `docs/07-poc-extractor.md`: el generador y el extractor.
- Estos cuatro docs son antecedente (el Midland de antes). Sus recetas (`spike-btf`, `spike-btf-file`,
  `uapi-surface`, `uapi-extract`, `uapi-rust`, `poc-uapi`) salieron del justfile el 2026-12-02 porque no producen
  midland-uapi; siguen en la historia, en el commit 74ce2f4.
- El generador por manifiesto y `midland-kernel`: doc 12, en `core/kernel`.
- Lo generado no se versiona: William, 2026-12-02 (RFC 0007 §4 D, en platform/docs, queda respondida así).

## Trampas

- **El kernel se configura fuera del árbol** (`O=build/kernel`, allyesconfig, `LLVM=1`): el submódulo queda intacto.
- **git.kernel.org no soporta `--filter`:** para un clon parcial del kernel, usar el espejo de GitHub.
- **Rust, el toolchain:** está fijado en `rust-toolchain.toml` (1.98.1 con `rust-src`); el `rustup default`
  del usuario no importa dentro del repo. El 2026-12-01 algo dejó `stable` 1.100.1 como defecto y las recetas
  fallaban sin `rust-src` de esa versión.
- **Rust, target propio:** necesita `RUSTC_BOOTSTRAP=1`; Meson lo pone.
  - El crate generado no trae config de Cargo: quien lo compila pasa el target (`--target targets/…json` y
    `-Zbuild-std`), como `tests/hello/.cargo/config.toml` y el `cargo package` del CI.
  - A un consumidor por git no le llega: Cargo lee la config desde donde corre.

## Cómo se trabaja el repo: GitLab Flow

GitLab Flow, hoy, es el flujo de punta a punta: issue → MR → pipeline → merge a `main` → ambientes → Release. No es
un esquema de ramas. El diseño común a los repos de midland2 está en
[platform/docs, docs/gitlab-flow.md](https://gitlab.com/midland2/platform/docs/-/blob/feat/poc/docs/gitlab-flow.md).

Este diseño reemplaza dos reglas anteriores:
- las release branches `X.Y-stable`;
- las ramas de ambiente `staging` y `production`, que quedan descartadas.

**Las fuentes:**
- ["GitLab Flow with Duo"](https://about.gitlab.com/blog/2023/07/27/gitlab-flow-duo/) (julio de 2023), que
  reemplazó a la guía vieja `doc/topics/gitlab_flow.md`.
- [Branching strategies](https://docs.gitlab.com/user/project/repository/branches/strategies/).
- [Release CI/CD examples](https://docs.gitlab.com/user/project/releases/release_cicd_examples/).
- [Environments](https://docs.gitlab.com/ci/environments/).

**Lo que pidió William** (2026-12-01):
- "necesito que haga lo que recomenda gilab flow. y gitlab tiene gitlab packages. y debe tener la opcion de
  gestionar releases";
- "publicar en el gitlab packages en nuestro caso es cargo con git.. pero debe manejarse con el mismo CI/CD gitlab
  flow y SDLC".

**Las ramas: `main` y una rama por issue.**
- `main` está protegida: nadie hace push, los Maintainers unen y no se permite force push.
- No hay `staging`, `production` ni ramas por versión. La doc dice: "For many teams, the simplest approach is
  sensible and effective" y "Don’t implement a strategy that is more complex than your product needs".
- **En el modo PoC/MVP** (William: "lo que hiciste y escribiste esta ok. pero no cuando estamos en modo mvp o
  poc"), la rama de feature es una sola, `feat/poc`, con un solo MR a `main`. Se une cuando la feature está
  completa: "el tamano del MR lo da la feature".

**El ciclo (SDLC):**
1. **Un issue** describe el estado que se busca.
2. **Una rama por issue,** desde `main`, con el número adelante: `36-control-de-flujo`.
3. **El MR se abre temprano, en borrador** (`Draft:`), con `Closes #N` en la descripción. "Merge requests are where
   solutions are developed". Cada push corre el pipeline del MR: "As updates are applied to a feature branch via
   merge requests, pipelines — if defined — are automatically executed".
4. **El MR sale del borrador** con el pipeline en verde y se une con merge commit, sin squash ni fast-forward. El
   mensaje del merge lleva `Closes #N` y `See merge request !M`, y de ahí salen las notas de la Release.
5. **El pipeline de `main` despliega a `staging` solo.** El de `production` espera el botón: "Continuous delivery is
   the frequent release of code by triggering the deployments manually (e.g., to production)".
6. **Lo publicado no se reescribe:** nada de rebase ni force push sobre commits que ya están en GitLab.

**El pipeline** (`.gitlab-ci.yml`), por ahora sólo CI (William, 2026-12-02: "cree el CI. por ahora."): en cada
commit y en cada MR, que el código del repo esté sano, rápido y sin el kernel. Todo en el stage `check`:
- **`backend-fmt-clippy-test`:** `cargo fmt --check` (`rustfmt.toml`: 120 columnas), `cargo clippy -D warnings` y `cargo test`, que
  genera el crate desde el IR de ejemplo (`backend/tests/fixture-v1.json`) y verifica que compile.
- **El extractor, sin el kernel** (`meson setup build -Dextraer=disabled`, LLVM 19 fijado con los paquetes
  versionados de Debian): `extractor-formato` (clang-format-check), `extractor-lint` (clang-tidy),
  `extractor-unit`, `extractor-integracion` (las dos con reporte JUnit) y `extractor-cobertura` (clang
  `-fprofile-instr-generate -fcoverage-mapping`, `llvm-cov`; el % de líneas en el job y el reporte Cobertura en el
  MR). Reemplazan a `compila-extractor`.
- **`cargo-deny-sin-libc`:** `cargo deny check bans` (`deny.toml`).
- **`version`** (en el MR, como aviso) y **`secret_detection`** (con `AST_ENABLE_MR_PIPELINES`: la plantilla sólo
  lo corre en pipelines de rama, y con un MR abierto no hay).

El CD (extraer la UAPI del kernel, generar el crate, probarlo y publicarlo) se arma después. Corre en el runner de
midland2 (en la máquina de William, podman sin root); los runners compartidos de GitLab están apagados para el grupo.

## Convenciones

- Docs y commits en español, con el porqué; código e identificadores en inglés.
- Toda pregunta de arquitectura va primero a un RFC; el ADR sólo registra lo que William decidió ahí, con su
  cita. Los RFC de todo Midland viven en [platform/docs](https://gitlab.com/midland2/platform/docs).
- Los docs distinguen lo **medido** (con fuente o comando) de la **inferencia** (marcada como tal).
- Nada entra sin test. Los tests corren contra el kernel real, no contra mocks.
- Los submódulos se fijan a un commit; mover uno invalida lo medido hasta re-medir.
- Nunca `git commit -a` ni `git add -A`: rutas explícitas. Nunca `push --force`.
