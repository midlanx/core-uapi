//! midland-uapi: la UAPI del kernel de Linux en Rust (syscalls, ioctls, constantes y layouts).
//!
//! Sin libc y sin std: habla con el kernel con la instrucción `syscall`. Lo que sale del IR del generador
//! (`UAPI.merged.json`, de core-generator) está en `src/gen/`, que escribe `midland-uapi-rust` y no se edita a mano;
//! el resto (este archivo, `arch` y `fd`) es código escrito a mano.
#![no_std]

// ── escrito a mano ──
pub mod arch;
pub mod fd;

// ── generado desde el IR (src/gen/) ──
// Cada archivo de src/gen/ es un módulo con `#[path]`: la ruta pública queda `midland_uapi::raw`, no
// `midland_uapi::gen::raw` (y `gen` es una palabra reservada en la edición 2024).
#[path = "gen/consts.rs"]
pub mod consts;
#[path = "gen/disponible.rs"]
pub mod disponible;
#[path = "gen/ioctl.rs"]
pub mod ioctl;
// owned.rs convierte cada fd (i32) al tipo del kernel del parámetro con `as`, sea cual sea: cuando el parámetro ya es
// i32, el `as` no hace nada y clippy lo marca.
#[allow(clippy::unnecessary_cast)]
#[path = "gen/owned.rs"]
pub mod owned;
#[path = "gen/raw.rs"]
pub mod raw;
#[path = "gen/types.rs"]
pub mod types;

// Lo que sale del IR y va en la raíz del crate: KERNEL_REV, MANIFEST_SHA256 (y MANIFEST_SHA256_<FEATURE> bajo su cfg)
// y los números de syscall que usa fd.rs (`nr`).
#[path = "gen/meta.rs"]
mod meta;
use meta::nr;
pub use meta::*;
