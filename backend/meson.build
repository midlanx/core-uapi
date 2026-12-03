# El backend (Rust), compilado por cargo en su propio target/ dentro del builddir. cargo corre con -C /: así no ve el
# [patch] del árbol ~/midland2, que apunta al crate que esto mismo genera.
backend = custom_target('backend',
  output: ['midland-uapi-rust', 'midland-uapi-merge', 'midland-uapi-clang'],
  input: [meson.project_source_root() / 'Cargo.toml', meson.project_source_root() / 'Cargo.lock'],
  command: [cargo, '-Z', 'unstable-options', '-C', '/', 'build', '--release', '--quiet', '--locked',
            '--manifest-path', meson.project_source_root() / 'Cargo.toml', '-p', 'midland-uapi-rust',
            '--target-dir', meson.current_build_dir() / 'cargo', '--artifact-dir', meson.current_build_dir()],
  env: rust_env,
  build_always_stale: true,
)
