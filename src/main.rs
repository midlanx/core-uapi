//! midland-uapi-rust: lee el IR del generador (UAPI.merged.json) y escribe `src/gen/` del crate `midland-uapi`.
//!
//! El crate vive en el repo (`midland-uapi/`) con lo que no sale del IR escrito a mano: Cargo.toml, lib.rs, arch.rs y
//! fd.rs. Este binario sólo lo rellena: types, raw, owned, consts, ioctl, disponible y meta, cada uno armado como
//! tokens (`quote`), validado como un archivo de Rust (`syn`) y escrito formateado (`prettyplease`). No lee C: lee el
//! IR, tipado (src/ir.rs).

mod coverage;
mod emit;
mod features;
mod ident;
mod ir;
mod render;
mod tokens;

use std::path::PathBuf;
use std::process::ExitCode;

/// Falla ruidoso: el mensaje y sale con 1.
pub fn die(msg: impl AsRef<str>) -> ! {
    eprintln!("FALLA: {}", msg.as_ref());
    std::process::exit(1);
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().collect();
    if args.len() != 3 {
        eprintln!("uso: midland-uapi-rust UAPI.merged.json DIR_DEL_CRATE   (el crate: midland-uapi/)");
        return ExitCode::from(2);
    }
    let crate_dir = PathBuf::from(&args[2]);
    let declared = features::declared(&crate_dir);
    let ir = ir::load(&args[1]).unwrap_or_else(|e| die(e));

    features::check_declared(&ir, &declared, &crate_dir.join("Cargo.toml"));
    features::check_gates(&ir);
    emit::syscalls::check_fd_semantics(&ir);

    let types = emit::types::emit(&ir);
    let syscalls = emit::syscalls::emit(&ir);
    let disponible = emit::disponible::emit(&ir);
    let consts = emit::consts::emit(&ir);
    let ioctl = emit::ioctls::emit(&ir);
    let meta = emit::meta::emit(&ir);
    let coverage = coverage::json(&ir, &types, &syscalls, &disponible);

    render::write_gen(
        &crate_dir,
        &[
            ("types.rs", types.file),
            ("raw.rs", syscalls.raw),
            ("owned.rs", syscalls.owned),
            ("consts.rs", consts),
            ("ioctl.rs", ioctl),
            ("disponible.rs", disponible.file),
            ("meta.rs", meta),
            ("COVERAGE.json", coverage),
        ],
    );

    println!("==> {}", crate_dir.join("src/gen").display());
    println!(
        "    tipos: {} ({} opacos) · asserts de layout: {}",
        ir.types.len(),
        types.opaque,
        types.asserts
    );
    println!(
        "    raw: {} syscalls · owned: {} con tipos de recurso · {} sin semántica suficiente",
        ir.syscalls.len(),
        syscalls.owned_ok.len(),
        syscalls.owned_skip.len()
    );
    println!("    constantes: {} · ioctls: {}", ir.constants.len(), ir.ioctls.len());
    println!(
        "    disponible: {} syscalls con prueba · {} en disponible::desde (desde la v{})",
        disponible.probes, disponible.in_desde, ir.disponibilidad.piso
    );
    if !disponible.unprobed.is_empty() {
        eprintln!(
            "aviso: syscalls con `desde` y sin `sondeo` en el manifiesto (sin prueba, sólo su versión en \
             disponible::desde): {}",
            disponible.unprobed.join(", ")
        );
    }
    println!("    owned: {}", syscalls.owned_ok.join(" "));
    ExitCode::SUCCESS
}
