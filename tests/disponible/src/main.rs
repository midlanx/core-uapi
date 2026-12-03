//! PoC del @available de Midland en Rust (2026-12-02). Midland corre en todo kernel desde la v4.0: lo que entró
//! después se llama con su prueba (`midland_uapi::disponible`), que sólo existe si el kernel lo tiene, y si no está
//! se usa la alternativa de siempre.
//!
//! Corre la misma lógica dos veces:
//! 1. en el kernel de la máquina;
//! 2. en un hijo con un filtro seccomp que hace que `clone3`, `futex_waitv` y `rseq` den ENOSYS, como en un kernel
//!    anterior a 4.18. El hijo tiene que detectarlo y usar las alternativas, con el mismo resultado.
#![no_std]
#![no_main]

use midland_uapi::consts::{EAGAIN, FUTEX_PRIVATE_FLAG, FUTEX_WAIT, PR_SET_NO_NEW_PRIVS, PR_SET_SECCOMP, SIGCHLD};
use midland_uapi::disponible::{Clone3, FutexWaitv, Rseq};
use midland_uapi::fd::STDOUT;
use midland_uapi::raw;
use midland_uapi::types::{clone_args, futex_waitv};

fn put(s: &str) {
    unsafe { raw::write(STDOUT.as_raw() as u32, s.as_ptr(), s.len() as u64) };
}

fn salir(code: i32) -> ! {
    unsafe { raw::exit_group(code) }
}

/// Un proceso hijo que termina con `codigo`: con `clone3` si el kernel la tiene; si no, con `clone` (v4.0).
/// Devuelve el código con que terminó el hijo, o -1.
fn hijo_que_sale_con(c3: Option<Clone3>, codigo: i32) -> i32 {
    let pid = match c3 {
        Some(c3) => {
            let mut args: clone_args = unsafe { core::mem::zeroed() };
            args.exit_signal = SIGCHLD as u64;
            unsafe { c3.clone3(&mut args, core::mem::size_of::<clone_args>() as u64) }
        }
        // clone(flags = SIGCHLD, stack = 0, …): un fork, la forma que tiene todo kernel.
        None => unsafe { raw::clone(SIGCHLD as u64, 0, core::ptr::null_mut(), core::ptr::null_mut(), 0) },
    };
    if pid == 0 {
        salir(codigo);
    }
    if pid < 0 {
        return -1;
    }
    let mut st = 0i32;
    let r = unsafe { raw::wait4(pid as i32, &mut st, 0, core::ptr::null_mut()) };
    if r != pid || st & 0x7f != 0 { -1 } else { (st >> 8) & 0xff }
}

/// Esperar en un futex cuyo valor no es el esperado: el kernel tiene que contestar EAGAIN sin dormir. Con
/// `futex_waitv` si está; si no, con `futex` (FUTEX_WAIT_PRIVATE, de siempre).
fn esperar_valor_distinto(fw: Option<FutexWaitv>) -> isize {
    let palabra: u32 = 1;
    match fw {
        Some(fw) => {
            let mut w = futex_waitv { val: 0, uaddr: &palabra as *const u32 as u64, flags: 2 /* FUTEX2_SIZE_U32 */ | 128 /* FUTEX2_PRIVATE */, __reserved: 0 };
            unsafe { fw.futex_waitv(&mut w, 1, 0, core::ptr::null_mut(), 1 /* CLOCK_MONOTONIC */) }
        }
        None => unsafe {
            raw::futex(&palabra as *const u32 as *mut u32, (FUTEX_WAIT | FUTEX_PRIVATE_FLAG) as i32, 0, core::ptr::null(),
                       core::ptr::null_mut(), 0)
        },
    }
}

/// La misma lógica en el kernel que haya: detecta, usa lo nuevo o la alternativa, y verifica el resultado.
/// Devuelve 0 si todo da lo esperado.
fn correr(nombre: &str) -> i32 {
    let c3 = Clone3::sondear();
    let fw = FutexWaitv::sondear();
    let rs = Rseq::sondear();
    put(nombre);
    put(if c3.is_some() { ": clone3 sí" } else { ": clone3 no (desde 5.3) -> clone" });
    put(if fw.is_some() { ", futex_waitv sí" } else { ", futex_waitv no (desde 5.16) -> futex" });
    put(if rs.is_some() { ", rseq sí\n" } else { ", rseq no (desde 4.18) -> sin caché por CPU\n" });
    let mut fallas = 0;
    let c = hijo_que_sale_con(c3, 7);
    put(if c == 7 { "    hijo: sale con 7, ok\n" } else { "    hijo: FALLA\n" });
    if c != 7 { fallas += 1; }
    let e = esperar_valor_distinto(fw);
    put(if e == -(EAGAIN as isize) { "    futex con valor distinto: EAGAIN, ok\n" } else { "    futex con valor distinto: FALLA\n" });
    if e != -(EAGAIN as isize) { fallas += 1; }
    fallas
}

/// Un filtro seccomp que hace que clone3 (435), futex_waitv (449) y rseq (334) den ENOSYS: un kernel anterior a 4.18.
/// Las constantes de seccomp y de BPF no están en el manifiesto (sólo las usa esta prueba): van a mano.
fn simular_kernel_viejo() -> bool {
    #[repr(C)]
    struct SockFilter { code: u16, jt: u8, jf: u8, k: u32 }
    #[repr(C)]
    struct SockFprog { len: u16, filter: *const SockFilter }
    const LD_W_ABS: u16 = 0x20; // BPF_LD | BPF_W | BPF_ABS
    const JEQ_K: u16 = 0x15; // BPF_JMP | BPF_JEQ | BPF_K
    const RET_K: u16 = 0x06; // BPF_RET | BPF_K
    const ALLOW: u32 = 0x7fff_0000; // SECCOMP_RET_ALLOW
    const ERRNO_ENOSYS: u32 = 0x0005_0000 | 38; // SECCOMP_RET_ERRNO | ENOSYS
    let prog = [
        SockFilter { code: LD_W_ABS, jt: 0, jf: 0, k: 0 }, // seccomp_data.nr
        SockFilter { code: JEQ_K, jt: 3, jf: 0, k: 435 },
        SockFilter { code: JEQ_K, jt: 2, jf: 0, k: 449 },
        SockFilter { code: JEQ_K, jt: 1, jf: 0, k: 334 },
        SockFilter { code: RET_K, jt: 0, jf: 0, k: ALLOW },
        SockFilter { code: RET_K, jt: 0, jf: 0, k: ERRNO_ENOSYS },
    ];
    let f = SockFprog { len: prog.len() as u16, filter: prog.as_ptr() };
    unsafe {
        raw::prctl(PR_SET_NO_NEW_PRIVS as i32, 1, 0, 0, 0) == 0
            && raw::prctl(PR_SET_SECCOMP as i32, 2 /* SECCOMP_MODE_FILTER */, &f as *const SockFprog as u64, 0, 0) == 0
    }
}

fn main() -> i32 {
    let mut fallas = correr("kernel de la máquina");
    // El hijo instala el filtro (no se puede sacar: por eso en un hijo) y corre lo mismo.
    let pid = unsafe { raw::clone(SIGCHLD as u64, 0, core::ptr::null_mut(), core::ptr::null_mut(), 0) };
    if pid == 0 {
        if !simular_kernel_viejo() {
            put("FALLA: no se pudo instalar el filtro seccomp\n");
            salir(77);
        }
        salir(correr("kernel viejo simulado (seccomp)"));
    }
    let mut st = 0i32;
    let r = unsafe { raw::wait4(pid as i32, &mut st, 0, core::ptr::null_mut()) };
    if r != pid || st & 0x7f != 0 {
        put("FALLA: el hijo del kernel viejo no terminó bien\n");
        fallas += 1;
    } else {
        let c = (st >> 8) & 0xff;
        if c == 77 { return 77; }
        fallas += c;
    }
    if fallas == 0 { put("disponible: OK\n"); 0 } else { fallas }
}

#[unsafe(no_mangle)]
extern "C" fn midland_start_rust(_sp: *const usize) -> ! {
    salir(main())
}

/// Punto de entrada: el kernel salta acá con %rsp apuntando a argc.
#[unsafe(no_mangle)]
#[unsafe(naked)]
pub extern "C" fn _start() -> ! {
    core::arch::naked_asm!(
        "xor ebp, ebp",
        "mov rdi, rsp",
        "and rsp, -16",
        "call {entry}",
        "ud2",
        entry = sym midland_start_rust,
    )
}

#[panic_handler]
fn panic(_: &core::panic::PanicInfo) -> ! {
    salir(101)
}
