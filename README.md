# midland2/core/uapi

`midland-uapi`: la UAPI del kernel de Linux en Rust (syscalls, ioctls, constantes y layouts), `no_std` y sin libc,
generada desde el kernel fijado (el submódulo `linux`) y los manifiestos (`manifest/`). Este repo tiene el generador:
`extractor/` (C23 con libclang, con Meson) y `backend/` (Rust, con Cargo). El crate no se versiona: lo genera Meson en
`build/midland-uapi` y lo publica el CI en el Package Registry de GitLab.

**Para entender la UAPI** (syscalls, ioctls, layouts, fds con dueño, cómo se genera el crate y el @available), con
diagramas animados: [La UAPI de Linux, con plastilina](https://claude.ai/artifact/7CibXBbmzFywHCrYHf3sJy). Es privada:
se comparte desde su menú Share.

```bash
git submodule update --init --checkout --depth 1 linux
CC=clang meson setup build
meson compile -C build        # el crate
meson test -C build           # las pruebas
```

Ver `CLAUDE.md`: el árbol `~/midland2`, las pruebas, el @available y GitLab Flow.
