# core-uapi: el crate midland-uapi, la UAPI del kernel de Linux en Rust (no_std, sin libc), desde el IR del generador
# (UAPI.merged.json, de midlanx/core-generator). Este repo no lee el kernel: sólo el IR.
#
#   meson setup build -Dir=/ruta/a/UAPI.merged.json && meson compile -C build   # el crate, en build/midland-uapi
#   meson test -C build                                                          # las pruebas
#
# midland-uapi-rust (backend/, Rust) arma cada archivo del crate con quote, lo valida con syn y lo escribe con
# prettyplease. Lo generado no se versiona: queda en <builddir>/midland-uapi.
project('midland-uapi',
  version: files('VERSION'),
  meson_version: '>= 1.4',
)

fs = import('fs')
cargo = find_program('cargo')
# El toolchain de Rust fijado (rust-toolchain.toml), explícito: cargo corre con -C / para no ver el [patch] del árbol
# ~/midland2 (apunta al crate que esto mismo genera), y desde / rustup no encuentra el rust-toolchain.toml.
toolchain = ''
foreach l : fs.read('rust-toolchain.toml').split('\n')
  if l.startswith('channel')
    toolchain = l.split('"')[1]
  endif
endforeach
rust_env = {'RUSTC_BOOTSTRAP': '1', 'RUSTUP_TOOLCHAIN': toolchain}

# midland-uapi-rust (backend/meson.build): backend[0].
subdir('backend')

# El crate, desde el IR del generador: build/midland-uapi.
ir_path = get_option('ir')
if ir_path != ''
  if not fs.is_file(ir_path)
    error('-Dir=' + ir_path + ': no existe (el IR del generador, UAPI.merged.json)')
  endif
  crate = custom_target('crate',
    output: 'midland-uapi',
    input: [ir_path, 'manifest/disponibilidad.tsv'],
    command: [backend[0], '@INPUT0@', '@OUTPUT@', '@INPUT1@'],
    build_by_default: true,
  )
endif

subdir('tests')
