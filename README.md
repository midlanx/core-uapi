# core-uapi

`midland-uapi`: la UAPI del kernel de Linux en Rust (syscalls, ioctls, constantes y layouts), `no_std` y sin libc.

El crate se genera desde el **IR** que publica [core-generator](https://github.com/midlanx/core-generator)
(`UAPI.merged.json`). Este repo no lee el kernel: sólo el IR. Es un solo paquete de Cargo: arma cada archivo del crate
con `quote`, lo valida con `syn` y lo escribe con `prettyplease`.

**Para entender la UAPI** (syscalls, ioctls, layouts, fds con dueño, cómo se genera el crate y el @available), con
diagramas animados: [La UAPI de Linux, con plastilina](https://claude.ai/artifact/7CibXBbmzFywHCrYHf3sJy). Es privada:
se comparte desde su menú Share.

```bash
cargo run --release -- /ruta/a/UAPI.merged.json build/midland-uapi disponibilidad.tsv   # el crate
cargo test --release                                                                      # el generador
```

Ver `CLAUDE.md`.
