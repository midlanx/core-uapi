# El kernel fijado configurado y compilado fuera del árbol (O=), sólo los .c que nombran los manifiestos: el
# extractor los lee con las mismas banderas con que kbuild los compila. Todo lo hace kbuild (make) y sus scripts.
kernel_dir = meson.current_build_dir()
kconfig = custom_target('kernel-config',
  output: '.config',
  input: '../kernel.config',
  command: [make, '-s', '-C', kernel, 'O=' + kernel_dir, 'LLVM=1', 'KCONFIG_ALLCONFIG=@INPUT@', 'allyesconfig'],
)
kernel_objs = custom_target('kernel-objs',
  output: 'objs.log',
  depends: kconfig,
  capture: true,
  command: [make, '-s', '-C', kernel, 'O=' + kernel_dir, 'LLVM=1', '-j' + nproc] + objs,
)
kernel_cc = custom_target('kernel-compile-commands',
  output: 'compile_commands.json',
  input: kernel_objs,
  command: [python, kernel / 'scripts/clang-tools/gen_compile_commands.py', '-d', kernel_dir, '-o', '@OUTPUT@'],
)
syscalls_h = custom_target('syscall_64_tbl.h',
  output: 'syscall_64_tbl.h',
  command: [sh, kernel / 'scripts/syscalltbl.sh', '--abis', 'common,64',
            kernel / 'arch/x86/entry/syscalls/syscall_64.tbl', '@OUTPUT@'],
)
# Los headers de la UAPI instalados por kbuild (headers_install): los usa la comparación con clang.
kernel_headers = custom_target('kernel-headers',
  output: 'headers',
  depends: kconfig,
  command: [make, '-s', '-C', kernel, 'O=' + kernel_dir, 'LLVM=1', 'INSTALL_HDR_PATH=' + kernel_dir / 'headers', 'headers_install'],
)
