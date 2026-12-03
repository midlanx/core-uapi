//! La instrucción `syscall` en x86_64. Escrito a mano: no sale del IR.
//!
//! Es la única parte que no sale del kernel: es la convención de llamada de la
//! arquitectura. Referencia: linux/tools/include/nolibc/arch-x86.h:184-197.
//! número en rax · argumentos en rdi rsi rdx r10 r8 r9 · retorno en rax
//! rcx y r11 se pisan · un retorno en [-4095, -1] es -errno.
//!
//! Las `syscallN` son `unsafe` por lo mismo, que dice su `# Safety`: el kernel hace lo que pidan el número y los
//! argumentos, y un argumento puede ser un puntero que el kernel lee o escribe.

use core::arch::asm;

/// `syscall` sin argumentos.
///
/// # Safety
/// `n` es una syscall y sus argumentos son válidos para ella (ver el módulo).
#[inline(always)]
pub unsafe fn syscall0(n: usize) -> usize {
    let r;
    unsafe { asm!("syscall", inlateout("rax") n => r, out("rcx") _, out("r11") _, options(nostack)) };
    r
}

/// `syscall` con 1 argumento.
///
/// # Safety
/// `n` es una syscall y sus argumentos son válidos para ella (ver el módulo).
#[inline(always)]
pub unsafe fn syscall1(n: usize, a1: usize) -> usize {
    let r;
    unsafe {
        asm!("syscall", inlateout("rax") n => r, in("rdi") a1,
             out("rcx") _, out("r11") _, options(nostack))
    };
    r
}

/// `syscall` con 2 argumentos.
///
/// # Safety
/// `n` es una syscall y sus argumentos son válidos para ella (ver el módulo).
#[inline(always)]
pub unsafe fn syscall2(n: usize, a1: usize, a2: usize) -> usize {
    let r;
    unsafe {
        asm!("syscall", inlateout("rax") n => r, in("rdi") a1, in("rsi") a2,
             out("rcx") _, out("r11") _, options(nostack))
    };
    r
}

/// `syscall` con 3 argumentos.
///
/// # Safety
/// `n` es una syscall y sus argumentos son válidos para ella (ver el módulo).
#[inline(always)]
pub unsafe fn syscall3(n: usize, a1: usize, a2: usize, a3: usize) -> usize {
    let r;
    unsafe {
        asm!("syscall", inlateout("rax") n => r, in("rdi") a1, in("rsi") a2, in("rdx") a3,
             out("rcx") _, out("r11") _, options(nostack))
    };
    r
}

/// `syscall` con 4 argumentos.
///
/// # Safety
/// `n` es una syscall y sus argumentos son válidos para ella (ver el módulo).
#[inline(always)]
pub unsafe fn syscall4(n: usize, a1: usize, a2: usize, a3: usize, a4: usize) -> usize {
    let r;
    unsafe {
        asm!("syscall", inlateout("rax") n => r, in("rdi") a1, in("rsi") a2, in("rdx") a3,
             in("r10") a4, out("rcx") _, out("r11") _, options(nostack))
    };
    r
}

/// `syscall` con 5 argumentos.
///
/// # Safety
/// `n` es una syscall y sus argumentos son válidos para ella (ver el módulo).
#[inline(always)]
pub unsafe fn syscall5(n: usize, a1: usize, a2: usize, a3: usize, a4: usize, a5: usize) -> usize {
    let r;
    unsafe {
        asm!("syscall", inlateout("rax") n => r, in("rdi") a1, in("rsi") a2, in("rdx") a3,
             in("r10") a4, in("r8") a5, out("rcx") _, out("r11") _, options(nostack))
    };
    r
}

/// `syscall` con 6 argumentos.
///
/// # Safety
/// `n` es una syscall y sus argumentos son válidos para ella (ver el módulo).
#[inline(always)]
pub unsafe fn syscall6(n: usize, a1: usize, a2: usize, a3: usize, a4: usize, a5: usize, a6: usize) -> usize {
    let r;
    unsafe {
        asm!("syscall", inlateout("rax") n => r, in("rdi") a1, in("rsi") a2, in("rdx") a3,
             in("r10") a4, in("r8") a5, in("r9") a6, out("rcx") _, out("r11") _, options(nostack))
    };
    r
}
