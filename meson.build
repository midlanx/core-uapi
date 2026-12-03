# core/uapi: genera midland-uapi, la UAPI del kernel de Linux en Rust, desde el kernel fijado (el submódulo linux) y
# los manifiestos (manifest/). Lo generado no se versiona: queda en <builddir>/midland-uapi y el CI lo publica.
#
#   git submodule update --init --checkout --depth 1 linux   # el kernel fijado
#   meson setup build && meson compile -C build              # el crate, en build/midland-uapi
#   meson test -C build                                      # las pruebas
#
# Cada paso corre la herramienta propia: make (kbuild) para configurar y compilar los .c que nombran los manifiestos,
# el extractor (C23, acá) para leer el kernel con clang, cargo para el backend (backend/, Rust) y el backend para
# juntar las features y escribir el crate.
project('midland-uapi', 'c',
  version: files('VERSION'),
  meson_version: '>= 1.4',
  default_options: [
    'c_std=c23',
    'warning_level=3',
    'werror=true',
    'buildtype=debugoptimized',
    'b_sanitize=address,undefined',
    'b_lundef=false',  # requerido por los sanitizers con clang
  ],
)

fs = import('fs')
kernel = meson.project_source_root() / 'linux'
hay_kernel = fs.is_file(kernel / 'Makefile')
extraer = get_option('extraer').require(hay_kernel,
  error_message: 'falta el kernel fijado en linux/: git submodule update --init --checkout --depth 1 linux').allowed()

subdir('extractor')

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

# Los manifiestos: la base y una feature de Cargo por manifiesto (todas apagadas por omisión en el crate).
base = 'manifest/base.manifest'
features = ['audio', 'senales', 'wayland']

# Los .c del kernel que nombran los manifiestos (`src` y `tu`): el extractor los lee con las banderas reales de kbuild.
manifests = [base]
foreach f : features
  manifests += 'manifest/features/' + f + '.manifest'
endforeach
objs = []
foreach m : manifests
  foreach l : fs.read(m).split('\n')
    w = l.split('#')[0].strip().split()
    if w.length() >= 2 and (w[0] == 'src' or w[0] == 'tu')
      o = w[1].replace('.c', '.o')
      if o not in objs
        objs += o
      endif
    endif
  endforeach
endforeach

# El backend (Rust) con cargo: backend/meson.build. backend[0] escribe el crate, backend[1] junta las features y
# backend[2] es la comparación con clang.
subdir('backend')

if extraer
# Sólo para extraer del kernel: kbuild (make) y sus scripts.
make = find_program('make')
python = find_program('python3')
sh = find_program('sh')
nproc = run_command('nproc', check: true).stdout().strip()
rev = run_command('git', '-C', kernel, 'rev-parse', 'HEAD', check: true).stdout().strip()

# 1. kbuild: el kernel fijado configurado (allyesconfig, con kernel.config encima) fuera del árbol, en build/kernel.
subdir('kernel')

# 2. El extractor sobre el kernel: un IR (JSON) por manifiesto.
ir_base = custom_target('ir-base',
  output: 'UAPI.json',
  input: [base, kernel_cc, syscalls_h],
  command: [extractor, '--kernel', kernel, '--kbuild', kernel_dir, '--tbl', '@INPUT2@', '--rev', rev,
            '--config', 'allyesconfig', '--manifest', '@INPUT0@', '--manifest-sha256', fs.hash(base, 'sha256'),
            '--out', '@OUTPUT@'],
)
feature_irs = []
foreach f : features
  m = 'manifest/features/' + f + '.manifest'
  feature_irs += custom_target('ir-' + f,
    output: 'UAPI-' + f + '.json',
    input: [m, kernel_cc, syscalls_h],
    command: [extractor, '--kernel', kernel, '--kbuild', kernel_dir, '--tbl', '@INPUT2@', '--rev', rev,
              '--config', 'allyesconfig', '--manifest', '@INPUT0@', '--manifest-sha256', fs.hash(m, 'sha256'),
              '--out', '@OUTPUT@'],
  )
endforeach

# 4. Las features juntadas con la base en un IR, y el crate: build/midland-uapi.
merge_args = []
foreach i : range(features.length())
  merge_args += features[i] + '=@INPUT' + (i + 1).to_string() + '@'
endforeach
ir = custom_target('ir',
  output: 'UAPI.merged.json',
  input: [ir_base] + feature_irs,
  command: [backend[1], '@INPUT0@', '@OUTPUT@'] + merge_args,
)
crate = custom_target('crate',
  output: 'midland-uapi',
  input: [ir, 'manifest/disponibilidad.tsv'],
  command: [backend[0], '@INPUT0@', '@OUTPUT@', '@INPUT1@'],
  build_by_default: true,
)

subdir('tests')
endif
