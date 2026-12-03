# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

# midlanx/core-uapi

**`midland-uapi`**, la UAPI del kernel de Linux en Rust: syscalls, ioctls, constantes y layouts, `no_std` y sin libc.
Se genera desde el **IR** de [core-generator](https://github.com/midlanx/core-generator) (`UAPI.merged.json`). **Este
repo no lee el kernel: sólo el IR** (William, 2026-12-02: midland-uapi es un repo aparte; "no dijo que solo necesitaba
el IR?"). El crate generado no se versiona: lo escribe `cargo run` en `build/midland-uapi`.

Es el piso del grafo de core: `uapi ← kernel ← alloc ← rt`.

## Qué hay

**Un solo paquete de Cargo, sin workspace y sin Meson** (William, 2026-12-02: "soy yo al unico que le parece estupido
un workspace de un solo crate?"; Meson sólo envolvía comandos de cargo una vez que el repo dejó de leer el kernel):

- `src/main.rs` (`midland-uapi-rust`, el binario por omisión de `cargo run`): el IR → el crate. Cada archivo del crate
  (`types.rs`, `raw.rs`, `owned.rs`, `consts.rs`, `ioctl.rs`, `disponible.rs`, `lib.rs`) se arma como tokens con
  `quote!`, se valida como un archivo de Rust con `syn` (si no es Rust válido, falla ruidoso) y se escribe con
  `prettyplease` (William, 2026-12-02: "hagale solo con syn quote y pretty please"). Las plantillas escritas a mano
  (`templates/arch.rs`, `templates/fd.rs`) se validan con `syn` y se copian tal cual, con sus comentarios. El
  `Cargo.toml` del crate es TOML y va como texto.
- `disponibilidad.tsv`: el @available (desde qué versión del kernel existe cada syscall o ítem que usa Midland).
- `targets/x86_64-unknown-linux-midland.json`: el target propio, para las pruebas.
- `tests/fixture.rs` y `tests/fixture-v1.json`: el `cargo test` del generador (el crate desde un IR de ejemplo).
- `tests/hello` y `tests/disponible`: paquetes aparte (cada uno con su `[workspace]` vacío) que consumen el crate
  generado y compilan para el target propio.
- **Lo de Vulkan queda tal cual** (`src/bin/vulkan.rs`, `src/bin/vk_oracle.rs`, `manifest/midland-vk.manifest`;
  William: "vulkan aun no se toca queda roto"). Compila, pero no está en las pruebas. **Abierto:** dónde va
  `midland-vk.manifest`. William, 2026-12-02: "el manifiesto de midland-vk.manifest debiera estar en generator, no? y
  ser una feature de la uapi. como audio.. u el resto. pero es interesante por que vulkan no hace parte de la uapi. por
  ahora dejalo aca mientras decidimos".

**Medido el 2026-12-02:** el crate generado con `quote`/`syn`/`prettyplease` es igual, como árbol de sintaxis, al que
generaba el backend de texto anterior, en los 7 archivos (~122.000 tokens); sólo cambian los textos de doc y las comas
finales que agrega `prettyplease`.

## Comandos

Sin justfile: cada cosa con su herramienta (William, 2026-12-02: "quiero que just .. no remplace cargo .. meson..").

```bash
# el crate, desde el IR del generador (una Release de core-generator o un build local): build/midland-uapi
cargo run --release --locked -- /ruta/a/UAPI.merged.json build/midland-uapi disponibilidad.tsv

cargo fmt --check && cargo clippy --all-targets --locked -- -D warnings
cargo test --release --locked                      # el generador: el crate desde el IR de ejemplo, y que compile

# con el crate generado (piden rust-src: rustup component add rust-src)
(cd tests/hello && RUSTC_BOOTSTRAP=1 cargo run --release --locked)
(cd tests/hello && RUSTC_BOOTSTRAP=1 cargo build --release --locked --features compile_fail_demo)   # tiene que fallar: E0382
(cd tests/disponible && RUSTC_BOOTSTRAP=1 cargo run --release --locked)

# sin libc: ninguna libc en el código de Rust, ni transitiva (deny.toml)
for m in Cargo.toml tests/hello/Cargo.toml tests/disponible/Cargo.toml; do cargo deny --manifest-path $m check bans; done
```

**Las pruebas:**
- `cargo test`: escribe el crate desde un IR de ejemplo (`tests/fixture-v1.json`) y verifica que compile. No necesita
  el IR real.
- `hello`: un binario `no_std` que usa sólo el crate (fd con dueño, Drop cierra, errno tipado); con
  `compile_fail_demo` no compila (E0382: usar un fd ya cerrado).
- `disponible`: el @available en el kernel de la máquina y en uno viejo simulado con seccomp.
- `hello` y `disponible` se corren desde su carpeta: así cargo lee su `.cargo/config.toml` (el target propio y
  `build-std`), que pide `RUSTC_BOOTSTRAP=1`. Consumen el crate en `build/midland-uapi`.

`hello` y `disponible` corren con `--locked` contra su `Cargo.lock`, que fija la versión del crate generado: el cambio
que sube `VERSION` regenera esos locks (`cargo update -p midland-uapi --manifest-path tests/<x>/Cargo.toml`).

## Trampas

- **Rust, el toolchain:** está fijado en `rust-toolchain.toml` (1.98.1 con `rust-src`); el `rustup default` del
  usuario no importa dentro del repo.
- **Rust, target propio:** necesita `RUSTC_BOOTSTRAP=1`. El crate generado no trae config de Cargo:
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
