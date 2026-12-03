# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

# midlanx/core-uapi

**`midland-uapi`**, la UAPI del kernel de Linux en Rust: syscalls, ioctls, constantes y layouts, `no_std` y sin libc.
Se genera desde el **IR** de [core-generator](https://github.com/midlanx/core-generator) (`UAPI.merged.json`). **Este
repo no lee el kernel: sólo el IR** (William, 2026-12-02: midland-uapi es un repo aparte; "no dijo que solo necesitaba
el IR?"). El crate generado no se versiona: lo genera Meson en `build/midland-uapi`.

Es el piso del grafo de core: `uapi ← kernel ← alloc ← rt`.

## Qué hay

- `backend/` (Rust, `midland-uapi-rust`): el IR → el crate. Cada archivo del crate (`types.rs`, `raw.rs`, `owned.rs`,
  `consts.rs`, `ioctl.rs`, `disponible.rs`, `lib.rs`) se arma como tokens con `quote!`, se valida como un archivo de
  Rust con `syn` (si no es Rust válido, falla ruidoso) y se escribe con `prettyplease` (William, 2026-12-02: "hagale
  solo con syn quote y pretty please"). Las plantillas escritas a mano (`backend/templates/arch.rs`, `fd.rs`) se
  validan con `syn` y se copian tal cual, con sus comentarios. El `Cargo.toml` del crate es TOML y va como texto.
- `manifest/disponibilidad.tsv`: el @available (desde qué versión del kernel existe cada syscall o ítem que usa
  Midland).
- `targets/x86_64-unknown-linux-midland.json`: el target propio, para las pruebas.
- `tests/`: `hello` y `disponible`, paquetes que consumen el crate generado y compilan para el target propio.
- **Lo de Vulkan queda tal cual** (`backend/src/bin/vulkan.rs`, `vk_oracle.rs`, `manifest/midland-vk.manifest`;
  William: "vulkan aun no se toca queda roto"). Compila, pero no está en el build de Meson ni en las pruebas.

**Medido el 2026-12-02:** el crate generado con `quote`/`syn`/`prettyplease` es igual, como árbol de sintaxis, al que
generaba el backend de texto anterior, en los 7 archivos (~122.000 tokens); sólo cambian los textos de doc y las comas
finales que agrega `prettyplease`.

## Comandos

Sin justfile: cada cosa con su herramienta (William, 2026-12-02: "quiero que just .. no remplace cargo .. meson..").

```bash
meson setup build -Dir=/ruta/a/UAPI.merged.json   # el IR del generador (una Release o un build local)
meson compile -C build                            # el crate: build/midland-uapi
meson test -C build                               # las pruebas
cargo fmt --check && cargo clippy --all-targets --locked -- -D warnings && cargo test --locked   # backend/
```

**Las pruebas** (`meson test -C build`):
- `backend`: el `cargo test` de `midland-uapi-rust`: escribe el crate desde un IR de ejemplo
  (`backend/tests/fixture-v1.json`) y verifica que compile. No necesita el IR real.
- Con el IR: `hello` (un binario `no_std` que usa sólo el crate: fd con dueño, Drop cierra, errno tipado), `hello sin
  usar un fd cerrado` (no compila: E0382) y `disponible` (el @available en el kernel de la máquina y en uno viejo
  simulado con seccomp). Compilan para el target propio con `build-std`: piden `rustup component add rust-src`.
- `sin libc: <paquete>`: `cargo deny check bans` con `deny.toml` (ninguna libc en el código de Rust, ni transitiva).

`hello` y `disponible` corren con `--locked` contra su `Cargo.lock`, que fija la versión del crate generado: el cambio
que sube `VERSION` regenera esos locks (`cargo update -p midland-uapi --manifest-path tests/<x>/Cargo.toml`).

cargo corre con `-C /` en todos los pasos de Meson, para no ver el `[patch]` del árbol `~/midland2` (apunta al crate
que esto mismo genera).

## Trampas

- **Rust, el toolchain:** está fijado en `rust-toolchain.toml` (1.98.1 con `rust-src`); el `rustup default` del
  usuario no importa dentro del repo.
- **Rust, target propio:** necesita `RUSTC_BOOTSTRAP=1`; Meson lo pone. El crate generado no trae config de Cargo:
  quien lo compila para el target propio pasa `--target targets/…json` y `-Zbuild-std`, como
  `tests/hello/.cargo/config.toml`.

## Cómo se trabaja el repo: GitHub Flow

El repo vive en [github.com/midlanx/core-uapi](https://github.com/midlanx/core-uapi). Arrancó el 2026-12-02 sin la
historia de GitLab (William: "van sin historia. empiezan como están ahora los repos").

- `main` protegida: todo entra por PR; nadie hace push directo ni force push. **Los PR los une William**, nunca un
  agente.
- Una rama por cambio, desde `main`, con nombre `tipo/descripcion`, y un PR. Commits y títulos de PR con Conventional
  Commits.
- La versión tiene una sola fuente: `VERSION`.

El CI/CD de este repo está pendiente.

## Convenciones

- Docs en español, con el porqué; código e identificadores en inglés.
- Los docs distinguen lo **medido** (con fuente o comando) de la **inferencia** (marcada como tal).
- Nada entra sin test.
- Nunca `git commit -a` ni `git add -A`: rutas explícitas. Nunca `push --force`.
