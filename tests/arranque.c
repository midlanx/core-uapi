/* El arranque de los programas de la comparación con clang: nolibc (la libc mínima del kernel,
 * tools/include/nolibc) pone _start, que llama a main, y lo que el compilador pide (memcpy, memset…). El main
 * lo pone el programa (el de C, o el staticlib de Rust). */
#include "nolibc.h"
