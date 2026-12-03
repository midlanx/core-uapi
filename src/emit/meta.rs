//! meta.rs: lo que sale del IR y va en la raíz del crate (lib.rs lo reexporta): la revisión del kernel, el SHA-256 de
//! cada manifiesto y los números de syscall que usa el código escrito a mano (fd.rs).

use crate::die;
use crate::ir::Ir;
use crate::render;
use crate::tokens::{cfg, doc, doc_mod, generated, lit};
use quote::{format_ident, quote};
use std::path::Path;

pub fn emit(ir: &Ir) -> String {
    // OwnedFd cierra con `close`: tiene que estar en la base, sin feature.
    let close_nr = ir
        .syscalls
        .iter()
        .find(|s| s.name == "close" && s.gate.is_empty())
        .map(|s| lit(s.nr))
        .unwrap_or_else(|| die("OwnedFd necesita `close` en el IR (procesá fs/open.c)"));
    let rev = &ir.kernel.rev;
    let msha = match &ir.manifest {
        Some(m) => {
            let h = &m.sha256;
            quote!(Some(#h))
        }
        None => quote!(None),
    };
    let features = ir.features.iter().map(|f| {
        let file = Path::new(&f.manifest.path)
            .file_name()
            .and_then(|n| n.to_str())
            .unwrap_or("?");
        let d = doc(format!("SHA-256 del manifiesto de la feature `{}` ({file}).", f.name));
        let cfg = cfg(std::slice::from_ref(&f.name));
        let c = format_ident!("MANIFEST_SHA256_{}", f.name.to_uppercase());
        let sha = &f.manifest.sha256;
        quote! {
            #d
            #cfg
            pub const #c: &str = #sha;
        }
    });
    let h0 = generated();
    let h1 = doc_mod(format!("Del kernel {rev} ({}).", ir.kernel.arch));
    let dr = doc("Revisión del kernel de la que salen estos tipos y constantes.");
    let dm = doc("SHA-256 del manifiesto que acotó la extracción; `None` si se extrajo sin manifiesto.");
    let dn = doc("Números de syscall que usa el código escrito a mano (fd.rs).");
    render::file(
        "meta.rs",
        quote! {
            #h0
            #h1

            #dr
            pub const KERNEL_REV: &str = #rev;
            #dm
            pub const MANIFEST_SHA256: Option<&str> = #msha;
            #(#features)*

            #dn
            pub(crate) mod nr {
                pub const CLOSE: usize = #close_nr;
            }
        },
    )
}
