# core-uapi

`midland-uapi`: la UAPI del kernel de Linux en Rust (syscalls, ioctls, constantes y layouts), `no_std` y sin libc.

El crate vive en [`midland-uapi/`](midland-uapi/): lo que no sale del kernel está escrito a mano (`Cargo.toml`,
`lib.rs`, la instrucción `syscall`, los fds con dueño), y lo que sale del **IR** que publica
[core-generator](https://github.com/midlanx/core-generator) (`UAPI.merged.json`) lo escribe el generador de la raíz en
`midland-uapi/src/gen/`, que no se versiona. Este repo no lee el kernel: sólo el IR. El generador arma cada archivo con
`quote`, lo valida con `syn` y lo escribe con `prettyplease`.

**Para entender la UAPI** (syscalls, ioctls, layouts, fds con dueño, cómo se genera el crate y el @available), con
diagramas animados: [La UAPI de Linux, con plastilina](https://claude.ai/artifact/7CibXBbmzFywHCrYHf3sJy). Es privada:
se comparte desde su menú Share.

```bash
cargo run --release --locked -- /ruta/a/UAPI.merged.json midland-uapi   # rellena midland-uapi/src/gen/
cargo test --release --locked                                            # el generador
(cd midland-uapi && cargo clippy --all-features --locked)                # el crate, ya generado
```

Ver `CLAUDE.md`.
