//! Recursos con dueño: el fd. Escrito a mano: no sale del IR.
//!
//! El IR dice QUÉ syscalls crean, prestan o consumen un fd (extraído de los cuerpos
//! del kernel). Este archivo dice CÓMO se representa eso en Rust: `OwnedFd` se cierra
//! exactamente una vez (Drop), `BorrowedFd` no puede sobrevivir a su dueño.

use core::marker::PhantomData;

/// Error del kernel: el valor positivo de -errno. El kernel no tiene `errno` global.
#[derive(Copy, Clone, PartialEq, Eq, Debug)]
pub struct Errno(pub u16);

impl Errno {
    pub const EBADF: Errno = Errno(9);
    pub const ENOENT: Errno = Errno(2);
}

/// Traduce el retorno crudo del kernel: [-4095, -1] es error.
#[inline(always)]
pub fn check(r: isize) -> Result<usize, Errno> {
    if (-4095..0).contains(&r) {
        Err(Errno((-r) as u16))
    } else {
        Ok(r as usize)
    }
}

/// Un fd del que este valor es dueño. Se cierra al salir de scope, una sola vez.
#[derive(Debug)]
pub struct OwnedFd {
    fd: i32,
}

impl OwnedFd {
    /// # Safety
    /// `fd` tiene que ser un fd abierto sin otro dueño.
    pub unsafe fn from_raw(fd: i32) -> Self {
        OwnedFd { fd }
    }

    pub fn as_raw(&self) -> i32 {
        self.fd
    }

    pub fn borrow(&self) -> BorrowedFd<'_> {
        BorrowedFd {
            fd: self.fd,
            _owner: PhantomData,
        }
    }

    /// Entrega el número sin cerrarlo (lo usa la syscall que lo consume).
    pub fn into_raw(self) -> i32 {
        let fd = self.fd;
        core::mem::forget(self);
        fd
    }
}

impl OwnedFd {
    /// Cierra y devuelve el error, para quien quiera saberlo. `Drop` no tiene a quién dárselo.
    pub fn close(self) -> Result<(), Errno> {
        let fd = self.into_raw();
        // El número de close sale del IR (crate::nr, en src/gen/meta.rs).
        check(unsafe { crate::arch::syscall1(crate::nr::CLOSE, fd as u32 as usize) } as isize).map(|_| ())
    }
}

impl Drop for OwnedFd {
    fn drop(&mut self) {
        let r = unsafe { crate::arch::syscall1(crate::nr::CLOSE, self.fd as u32 as usize) } as isize;
        // ADR 0003 §1: un EBADF al cerrar algo que creíamos nuestro es que otro ya lo cerró, y
        // ese otro pudo haber cerrado un fd ajeno. Fallar ruidoso (regla 5); con panic = "abort",
        // es un abort con mensaje. EINTR y EIO se ignoran: en Linux el fd queda cerrado igual.
        if r == -(Errno::EBADF.0 as isize) {
            panic!("OwnedFd {}: close dio EBADF; alguien más lo cerró", self.fd);
        }
    }
}

/// Un fd prestado: válido mientras viva su dueño.
#[derive(Copy, Clone, Debug)]
pub struct BorrowedFd<'a> {
    fd: i32,
    _owner: PhantomData<&'a OwnedFd>,
}

impl BorrowedFd<'_> {
    /// # Safety
    /// `fd` tiene que estar abierto mientras se use el préstamo.
    pub const unsafe fn borrow_raw(fd: i32) -> BorrowedFd<'static> {
        BorrowedFd {
            fd,
            _owner: PhantomData,
        }
    }

    pub fn as_raw(&self) -> i32 {
        self.fd
    }
}

/// Los fds estándar: los abre quien lanza el proceso, nadie en el proceso es dueño.
pub const STDIN: BorrowedFd<'static> = unsafe { BorrowedFd::borrow_raw(0) };
pub const STDOUT: BorrowedFd<'static> = unsafe { BorrowedFd::borrow_raw(1) };
pub const STDERR: BorrowedFd<'static> = unsafe { BorrowedFd::borrow_raw(2) };
