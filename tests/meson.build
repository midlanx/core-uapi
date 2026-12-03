# Las pruebas (meson test).
#
# Siempre: `backend`, el cargo test de midland-uapi-rust (escribe el crate desde un IR de ejemplo,
# backend/tests/fixture-v1.json, y verifica que compile), y `sin libc` del workspace.
#
# Con el IR (-Dir=…): hello y disponible, que consumen el crate generado (build/midland-uapi) y compilan para el target
# propio; y `sin libc` de esos dos paquetes, que dependen del crate.
#
# cargo corre con -C /: no ve el [patch] del árbol ~/midland2 (reescribe los Cargo.lock y --locked falla). Por eso el
# target propio va explícito (no se lee el .cargo/config.toml del paquete).
target_json = meson.project_source_root() / 'targets/x86_64-unknown-linux-midland.json'
sin_arbol = ['-Z', 'unstable-options', '-Z', 'json-target-spec', '-Z', 'build-std=core', '-C', '/']
propio = ['--release', '--quiet', '--locked', '--target', target_json]
tests_src = meson.current_source_dir()

test('backend', cargo,
  args: ['-Z', 'unstable-options', '-C', '/'] + ['test', '--release', '--quiet', '--locked', '--manifest-path',
        meson.project_source_root() / 'Cargo.toml', '--target-dir', meson.current_build_dir() / 'backend'],
  env: rust_env, timeout: 600)

con_crate = []
if ir_path != ''
  test('hello', cargo,
    args: sin_arbol + ['run'] + propio + ['--manifest-path', tests_src / 'hello/Cargo.toml',
          '--target-dir', meson.current_build_dir() / 'hello'],
    env: rust_env, depends: crate, timeout: 600)
  # Usar un fd después de entregarlo a close no compila (E0382). Falla al compilar por eso: el resto de la prueba hello
  # compila igual con y sin esta feature.
  test('hello sin usar un fd cerrado', cargo,
    args: sin_arbol + ['build'] + propio + ['--features', 'compile_fail_demo', '--manifest-path',
          tests_src / 'hello/Cargo.toml', '--target-dir', meson.current_build_dir() / 'hello'],
    env: rust_env, depends: crate, should_fail: true, timeout: 600)
  test('disponible', cargo,
    args: sin_arbol + ['run'] + propio + ['--manifest-path', tests_src / 'disponible/Cargo.toml',
          '--target-dir', meson.current_build_dir() / 'disponible'],
    env: rust_env, depends: crate, timeout: 600)
  con_crate = ['tests/hello/Cargo.toml', 'tests/disponible/Cargo.toml']
endif

# La regla dura de Rust: ninguna libc, ni transitiva (deny.toml). cargo deny corre desde / por lo mismo que cargo: sin
# el [patch] del árbol.
cargo_deny = find_program('cargo-deny')
foreach m : ['Cargo.toml'] + con_crate
  test('sin libc ' + m.replace('/', ' '), cargo_deny,
    args: ['--manifest-path', meson.project_source_root() / m, '--config', meson.project_source_root() / 'deny.toml',
           '--offline', 'check', 'bans'],
    workdir: '/', env: rust_env)
endforeach
