//! raw.rs y owned.rs: las syscalls.
//! - raw.rs: una `unsafe fn` por syscall, con los tipos del kernel.
//! - owned.rs: wrappers tipados a partir de la semántica del IR (crea/presta/consume fd, string de entrada). Sólo se
//!   emite cuando cada parámetro tiene semántica.

use super::disponible;
use crate::die;
use crate::ident::id;
use crate::ir::{Ir, Syscall, Ty};
use crate::render;
use crate::tokens::{cfg, doc, doc_mod, generated, lit, rust_ty};
use proc_macro2::TokenStream;
use quote::{format_ident, quote};
use std::collections::BTreeMap;

/// La frontera del diseño a mano: syscalls donde un wrapper "seguro" automático mentiría, aunque sus argumentos sean
/// escalares. Cada grupo dice por qué. Van a mano en L2.
const NEEDS_DESIGN: &[(&str, &[&str])] = &[
    (
        "cambian el mapa o la protección de la memoria",
        &[
            "mmap",
            "munmap",
            "mremap",
            "mprotect",
            "pkey_mprotect",
            "madvise",
            "brk",
            "mseal",
            "map_shadow_stack",
            "shmat",
            "shmdt",
            "remap_file_pages",
        ],
    ),
    (
        "crean o reemplazan procesos/hilos, o tocan el contexto de ejecución",
        &[
            "clone",
            "clone3",
            "fork",
            "vfork",
            "execve",
            "execveat",
            "rt_sigreturn",
            "set_tid_address",
            "arch_prctl",
            "prctl",
        ],
    ),
    (
        "punteros disfrazados de entero, convertidos en otro archivo del kernel",
        &["ptrace"],
    ),
    (
        "cierran o pisan fds por número: rompen la propiedad de OwnedFd",
        &["close_range", "dup2", "dup3"],
    ),
    (
        "acceso directo al hardware o a la segmentación",
        &["iopl", "ioperm", "modify_ldt"],
    ),
    (
        "cargan código arbitrario en el kernel o lo reinician",
        &[
            "init_module",
            "finit_module",
            "delete_module",
            "kexec_load",
            "kexec_file_load",
            "reboot",
        ],
    ),
    (
        "solo para los trampolines de uprobes del kernel",
        &["uprobe", "uretprobe"],
    ),
];

fn needs_design(name: &str) -> Option<&'static str> {
    NEEDS_DESIGN
        .iter()
        .find(|(_, l)| l.contains(&name))
        .map(|(why, _)| *why)
}

/// La semántica de fd que la capa Rust da por buena: estas syscalls devuelven un fd nuevo o un error, y el crate tiene
/// que darlas como OwnedFd (epoll_create* devuelve el error en un campo, FD_PREPARE del kernel 7.x: doc 12).
pub fn check_fd_semantics(ir: &Ir) {
    let bad: Vec<&str> = [
        "openat",
        "epoll_create",
        "epoll_create1",
        "inotify_init",
        "inotify_init1",
    ]
    .into_iter()
    .filter(|n| ir.syscalls.iter().any(|sc| sc.name == *n && !sc.returns.new_fd))
    .collect();
    if !bad.is_empty() {
        die(format!("el IR no marca new_fd en: {}", bad.join(", ")));
    }
}

pub struct Syscalls {
    pub raw: String,
    pub owned: String,
    pub owned_ok: Vec<String>,
    pub owned_skip: BTreeMap<String, String>,
}

/// La firma de una syscall: los nombres de los parámetros, sus tipos del kernel, y `syscallN(nr, args…)`.
pub struct Sig {
    pub names: Vec<proc_macro2::Ident>,
    pub tys: Vec<TokenStream>,
    pub decl: Vec<TokenStream>,
    pub sysn: proc_macro2::Ident,
    pub nr: proc_macro2::Literal,
    pub args: Vec<TokenStream>,
}

pub fn sig(sc: &Syscall) -> Sig {
    let names: Vec<_> = sc.params.iter().map(|p| id(&p.name)).collect();
    let tys: Vec<_> = sc.params.iter().map(|p| rust_ty(&p.ty)).collect();
    let decl = names.iter().zip(&tys).map(|(n, t)| quote!(#n: #t)).collect();
    let args = names.iter().map(|n| quote!(#n as usize)).collect();
    Sig {
        names,
        tys,
        decl,
        sysn: format_ident!("syscall{}", sc.params.len()),
        nr: lit(sc.nr),
        args,
    }
}

fn raw_fn(sc: &Syscall) -> TokenStream {
    let name = &sc.name;
    let fname = id(name);
    let cfg = cfg(&sc.gate);
    let Sig {
        decl,
        sysn,
        nr: nr_l,
        args,
        ..
    } = sig(sc);
    let mut docs = vec![doc(format!(
        "`{name}` — {}:{} — nr {}",
        sc.source.file, sc.source.line, sc.nr
    ))];
    for p in &sc.params {
        let user = if matches!(p.ty, Ty::Ptr { user: true, .. }) {
            ", __user"
        } else {
            ""
        };
        let fl = if p.flags.is_empty() {
            String::new()
        } else {
            format!(" [{}]", p.flags.join(", "))
        };
        docs.push(doc(format!("- `{}`: {}{user}{fl}", p.name, p.direction)));
    }
    if sc.returns.new_fd {
        docs.push(doc(format!(
            "- retorna: fd nuevo ({})",
            sc.returns.evidence.as_deref().unwrap_or("?")
        )));
    }
    // El @available: una syscall posterior al piso con sondeo se llama a través de su prueba (disponible.rs). La
    // función libre queda, deprecada, mientras los consumidores se pasan a la prueba. Sin sondeo no hay prueba a la
    // que mandar: queda sin deprecar, con su versión en la doc y en disponible::desde.
    let mut deprecated = quote!();
    if let Some(desde) = &sc.desde {
        if disponible::probe(sc).is_some() {
            let note = format!(
                "desde Linux {desde}: llamala con su prueba, midland_uapi::disponible::{}",
                disponible::probe_name(name)
            );
            deprecated = quote!(#[deprecated(note = #note)]);
        } else {
            docs.push(doc(format!(
                "- desde Linux {desde}, sin sondeo en el manifiesto: en un kernel anterior devuelve `-ENOSYS` \
                 (ver `disponible::desde::{name}`)."
            )));
        }
    }
    if sc.noreturn {
        quote! {
            #(#docs)*
            #deprecated
            #cfg
            #[inline(always)]
            pub unsafe fn #fname(#(#decl),*) -> ! {
                unsafe {
                    #sysn(#nr_l #(, #args)*);
                    core::hint::unreachable_unchecked()
                }
            }
        }
    } else {
        quote! {
            #(#docs)*
            #deprecated
            #cfg
            #[inline(always)]
            pub unsafe fn #fname(#(#decl),*) -> isize {
                unsafe { #sysn(#nr_l #(, #args)*) as isize }
            }
        }
    }
}

/// El wrapper con ownership, o por qué no lo hay.
fn owned_fn(sc: &Syscall) -> Result<TokenStream, String> {
    let name = &sc.name;
    if let Some(why) = needs_design(name) {
        return Err(format!("diseño a mano: {why}"));
    }
    let fname = id(name);
    let cfg = cfg(&sc.gate);
    let Sig { names, tys, .. } = sig(sc);
    let mut odecl = Vec::new();
    let mut ocall = Vec::new();
    for (p, (pn, raw_ty)) in sc.params.iter().zip(names.iter().zip(&tys)) {
        if p.has("hidden_ptr") {
            return Err(format!("`{pn}` es un entero que el kernel usa como puntero"));
        }
        if p.has("fd_consume") {
            odecl.push(quote!(#pn: OwnedFd));
            ocall.push(quote!(#pn.into_raw() as #raw_ty));
        } else if p.has("fd_borrow") {
            odecl.push(quote!(#pn: BorrowedFd<'_>));
            ocall.push(quote!(#pn.as_raw() as #raw_ty));
        } else if let Ty::Ptr { is_const, .. } = p.ty {
            if p.has("string") && is_const && p.direction == "in" {
                odecl.push(quote!(#pn: &core::ffi::CStr));
                ocall.push(quote!(#pn.as_ptr() as #raw_ty));
            } else {
                return Err(format!(
                    "`{pn}` es un puntero sin semántica de recurso todavía ({})",
                    p.direction
                ));
            }
        } else {
            odecl.push(quote!(#pn: #raw_ty));
            ocall.push(quote!(#pn));
        }
    }
    let call = quote!(raw::#fname(#(#ocall),*));
    let d = doc(format!("`{name}` — derivado de {}:{}", sc.source.file, sc.source.line));
    Ok(if sc.noreturn {
        quote! {
            #d
            #cfg
            pub fn #fname(#(#odecl),*) -> ! {
                unsafe { #call }
            }
        }
    } else if sc.returns.new_fd {
        let safety = doc("El IR dice que esta syscall crea un fd nuevo y el retorno es su número.");
        quote! {
            #d
            #safety
            #cfg
            pub fn #fname(#(#odecl),*) -> Result<OwnedFd, Errno> {
                let fd = check(unsafe { #call })?;
                Ok(unsafe { OwnedFd::from_raw(fd as i32) })
            }
        }
    } else {
        quote! {
            #d
            #cfg
            pub fn #fname(#(#odecl),*) -> Result<usize, Errno> {
                check(unsafe { #call })
            }
        }
    })
}

pub fn emit(ir: &Ir) -> Syscalls {
    let mut raw = Vec::new();
    let mut owned = Vec::new();
    let mut owned_ok = Vec::new();
    let mut owned_skip = BTreeMap::new();
    for sc in &ir.syscalls {
        raw.push(raw_fn(sc));
        match owned_fn(sc) {
            Ok(f) => {
                owned.push(f);
                owned_ok.push(sc.name.clone());
            }
            Err(why) => {
                owned_skip.insert(sc.name.clone(), why);
            }
        }
    }
    let gen_h = generated();
    let raw = {
        let h1 = doc_mod("Syscalls crudas con los tipos del kernel. Devuelven el valor del kernel sin tocar:");
        let h2 = doc_mod(">= 0 éxito, [-4095, -1] es -errno.");
        render::file(
            "raw.rs",
            quote! {
                #gen_h
                #h1
                #h2
                #![allow(clippy::missing_safety_doc)]
                #[allow(unused_imports)]
                use crate::types::*;
                use crate::arch::*;
                #(#raw)*
            },
        )
    };
    let owned = {
        let h1 = doc_mod("Wrappers con ownership, derivados de la semántica que el extractor sacó de los");
        let h2 = doc_mod("cuerpos del kernel (crea / presta / consume fd, string de entrada).");
        render::file(
            "owned.rs",
            quote! {
                #gen_h
                #h1
                #h2
                #![allow(deprecated)]
                #[allow(unused_imports)]
                use crate::fd::{check, BorrowedFd, Errno, OwnedFd};
                use crate::raw;
                #(#owned)*
            },
        )
    };
    Syscalls {
        raw,
        owned,
        owned_ok,
        owned_skip,
    }
}
