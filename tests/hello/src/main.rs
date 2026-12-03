//! Prueba del crate generado: Rust `no_std`, sin libc, sin std.
//! Todo pasa por `midland_uapi`, generado desde el kernel.
#![no_std]
#![no_main]

use midland_uapi::fd::{Errno, STDOUT};
use midland_uapi::{owned, raw};

use midland_uapi::consts::{AT_FDCWD, CLOCK_MONOTONIC};
use midland_uapi::types::__kernel_timespec;

// Sanity de la codificación de ioctl (el ejemplo del contrato del IR): si el generador arma
// mal el número, esto no compila.
const _: () = assert!(midland_uapi::ioctl::EVIOCGID == 0x8008_4502);
const _: () = assert!(midland_uapi::ioctl::EVIOCGRAB == 0x4004_4590);
const _: () = assert!(midland_uapi::ioctl::UI_DEV_CREATE == 0x5501);
const _: () = assert!(midland_uapi::ioctl::EVIOCGBIT(1, 96) == 0x8060_4521);

/// Termina el proceso. `exit_group` no está en el manifiesto de MidlandUI (no hay wrapper
/// generado): se invoca directo con la instrucción `syscall` del crate.
fn exit_group(code: i32) -> ! {
    unsafe {
        midland_uapi::arch::syscall1(231, code as usize);
        core::hint::unreachable_unchecked()
    }
}

fn put(s: &str) {
    // write: fd prestado (BorrowedFd) + buffer. El buffer todavía no tiene wrapper
    // tipado (el IR no sabe que buf y count van juntos), así que va por raw.
    unsafe { raw::write(STDOUT.as_raw() as u32, s.as_ptr(), s.len() as u64) };
}

fn put_num(mut v: u64) {
    let mut buf = [0u8; 20];
    let mut i = buf.len();
    loop {
        i -= 1;
        buf[i] = b'0' + (v % 10) as u8;
        v /= 10;
        if v == 0 {
            break;
        }
    }
    put(core::str::from_utf8(&buf[i..]).unwrap_or("?"));
}

fn main() -> i32 {
    put("hola desde midland (rust no_std)\n");

    // clock_gettime crudo (getpid no está en el manifiesto): el tp es del tipo del kernel.
    let mut ts = __kernel_timespec { tv_sec: 0, tv_nsec: 0 };
    let r = unsafe { raw::clock_gettime(CLOCK_MONOTONIC as i32, &mut ts) };
    if r != 0 || ts.tv_sec <= 0 {
        return 6;
    }
    put("monotonic: ");
    put_num(ts.tv_sec as u64);
    put(" s\n");

    // openat: el IR dice "crea fd nuevo" → devuelve OwnedFd.
    // filename: el IR dice "string de entrada" → &CStr.
    let fd = match owned::openat(AT_FDCWD, c"/dev/null", 0, 0) {
        Ok(fd) => fd,
        Err(_) => return 1,
    };
    let n = fd.as_raw();
    put("openat /dev/null -> OwnedFd ");
    put_num(n as u64);
    put("\n");

    // Drop cierra el fd. Para probarlo, se cierra el MISMO número a mano: tiene que dar EBADF.
    drop(fd);
    let r = unsafe { raw::close(n as u32) };
    put("tras drop, close crudo -> ");
    put(if r == -(Errno::EBADF.0 as isize) { "EBADF (Drop ya lo cerró)\n" } else { "OTRA COSA\n" });
    if r != -(Errno::EBADF.0 as isize) {
        return 2;
    }

    // close: el IR dice "consume el fd" → recibe OwnedFd por valor.
    let fd2 = match owned::openat(AT_FDCWD, c"/dev/null", 0, 0) {
        Ok(fd) => fd,
        Err(_) => return 3,
    };
    if owned::close(fd2).is_err() {
        return 4;
    }
    #[cfg(feature = "compile_fail_demo")]
    {
        // Usar el fd después de entregarlo a close: el compilador lo rechaza (E0382).
        let _ = fd2.as_raw();
    }
    put("close(OwnedFd) -> ok\n");

    // Un error real del kernel por la ruta tipada.
    match owned::openat(AT_FDCWD, c"/no/existe", 0, 0) {
        Err(e) if e == Errno::ENOENT => put("openat /no/existe -> ENOENT\n"),
        _ => return 5,
    }
    0
}

#[unsafe(no_mangle)]
extern "C" fn midland_start_rust(_sp: *const usize) -> ! {
    exit_group(main())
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
    exit_group(101)
}
