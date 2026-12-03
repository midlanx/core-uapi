//! midland-uapi-rust — lee el IR del generador (UAPI.merged.json) y escribe el crate `midland-uapi`, `no_std` y sin
//! libc:
//! - types.rs: structs/unions `repr(C)` con asserts de layout en tiempo de compilación contra los offsets que calculó
//!   clang. Si no coinciden, no compila.
//! - raw.rs: una `unsafe fn` por syscall, con los tipos del kernel.
//! - owned.rs: wrappers tipados a partir de la semántica del IR (crea/presta/consume fd, string de entrada). Sólo se
//!   emite cuando cada parámetro tiene semántica.
//! - consts.rs: una `pub const` por `#define` entero de los headers de los manifiestos.
//! - ioctl.rs: `_IOC` y una const (o `const fn`, si la macro lleva parámetros) por ioctl.
//! - disponible.rs: el @available (disponibilidad.tsv).
//!
//! El Rust no se escribe como texto: cada archivo se arma como tokens (`quote`), se valida como un archivo de Rust
//! (`syn`) y se escribe formateado (`prettyplease`). Las plantillas escritas a mano (arch.rs, fd.rs) se validan igual y
//! se copian tal cual, con sus comentarios. No lee C: lee el IR.

use proc_macro2::{Literal, TokenStream};
use quote::{format_ident, quote};
use serde_json::Value;
use std::collections::{BTreeMap, BTreeSet};
use std::path::PathBuf;
use std::process::ExitCode;
use std::{env, fs};

const ARCH_RS: &str = include_str!("../templates/arch.rs");
const FD_RS: &str = include_str!("../templates/fd.rs");

/// La frontera del diseño a mano: syscalls donde un wrapper "seguro" automático mentiría,
/// aunque sus argumentos sean escalares. Cada grupo dice por qué. Van a mano en L2.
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

mod ident;
use ident::id;

fn die(msg: impl AsRef<str>) -> ! {
    eprintln!("FALLA: {}", msg.as_ref());
    std::process::exit(1);
}

fn s<'a>(v: &'a Value, k: &str) -> &'a str {
    v[k].as_str()
        .unwrap_or_else(|| die(format!("IR inválido: falta '{k}' en {v}")))
}

fn i(v: &Value, k: &str) -> i64 {
    v[k].as_i64()
        .unwrap_or_else(|| die(format!("IR inválido: falta '{k}' en {v}")))
}

fn int_ty(size: i64, signed: bool) -> TokenStream {
    match (size, signed) {
        (1, true) => quote!(i8),
        (1, false) => quote!(u8),
        (2, true) => quote!(i16),
        (2, false) => quote!(u16),
        (4, true) => quote!(i32),
        (4, false) => quote!(u32),
        (8, true) => quote!(i64),
        (8, false) => quote!(u64),
        (16, true) => quote!(i128),
        (16, false) => quote!(u128),
        _ => die(format!("entero de {size} bytes")),
    }
}

/// Un número del IR como literal sin sufijo (el tipo lo da el contexto).
fn lit(n: i64) -> Literal {
    if n < 0 {
        die(format!("se esperaba un número no negativo: {n}"));
    }
    Literal::u64_unsuffixed(n as u64)
}

/// `#[doc = " …"]`: una línea de doc (`///`), con el espacio que deja prettyplease después de `///`.
fn doc(s: impl AsRef<str>) -> TokenStream {
    let s = format!(" {}", s.as_ref().replace(['\n', '\r'], " "));
    quote!(#[doc = #s])
}

/// `#![doc = " …"]`: una línea de doc del módulo (`//!`).
fn doc_mod(s: impl AsRef<str>) -> TokenStream {
    let s = format!(" {}", s.as_ref());
    quote!(#![doc = #s])
}

/// Valida el archivo como Rust (syn) y lo devuelve formateado (prettyplease). Si el Rust generado no es válido, falla
/// ruidoso con el archivo y el error de syn.
fn render(what: &str, tokens: TokenStream) -> String {
    let file: syn::File =
        syn::parse2(tokens).unwrap_or_else(|e| die(format!("{what}: el Rust generado no es válido: {e}")));
    prettyplease::unparse(&file)
}

// ── features de Cargo ────────────────────────────────────────────────────────
// El IR del generador marca cada ítem con `gate`: las features que lo habilitan. Vacío o ausente (el IR de un solo
// manifiesto) = la base, sin `cfg`.

fn gate(v: &Value) -> Vec<&str> {
    v["gate"]
        .as_array()
        .map(|a| {
            a.iter()
                .map(|g| g.as_str().unwrap_or_else(|| die(format!("gate inválido en {v}"))))
                .collect()
        })
        .unwrap_or_default()
}

/// El `#[cfg(...)]` que va antes de cada ítem con gate; nada para la base.
fn cfg(g: &[&str]) -> TokenStream {
    match g {
        [] => quote!(),
        [f] => quote!(#[cfg(feature = #f)]),
        fs => quote!(#[cfg(any(#(feature = #fs),*))]),
    }
}

/// Un ítem con gate `user` puede usar un tipo con gate `dep` si el tipo existe cada vez que existe el
/// ítem: el tipo es de la base, o cada feature que habilita al ítem también habilita al tipo.
fn visible(dep: &[&str], user: &[&str]) -> bool {
    dep.is_empty() || (!user.is_empty() && user.iter().all(|f| dep.contains(f)))
}

/// Los records que nombra un descriptor de tipo, a cualquier profundidad.
fn record_refs<'a>(t: &'a Value, out: &mut Vec<&'a str>) {
    match t {
        Value::Object(o) => {
            if o.get("kind").and_then(Value::as_str) == Some("record")
                && let Some(tag) = o.get("tag").and_then(Value::as_str)
            {
                out.push(tag);
            }
            o.values().for_each(|x| record_refs(x, out));
        }
        Value::Array(a) => a.iter().for_each(|x| record_refs(x, out)),
        _ => {}
    }
}

/// Falla si un tipo o una syscall usa un tipo que no existe con las mismas features: lo que arrastra un
/// ítem de una feature y no está en la base tiene que estar bajo esa feature.
fn check_gates(ir: &Value) {
    let types = ir["types"].as_array().map(Vec::as_slice).unwrap_or(&[]);
    let gates: BTreeMap<&str, Vec<&str>> = types.iter().map(|t| (s(t, "tag"), gate(t))).collect();
    let check = |what: String, item: &Value, body: &Value| {
        let mut refs = Vec::new();
        record_refs(body, &mut refs);
        let ug = gate(item);
        for r in refs {
            let dg = gates
                .get(r)
                .unwrap_or_else(|| die(format!("{what} usa `{r}`, que no está entre los tipos del IR")));
            if !visible(dg, &ug) {
                die(format!(
                    "{what} (features {ug:?}) usa el tipo `{r}`, que sólo existe con {dg:?}"
                ));
            }
        }
    };
    for t in types {
        check(format!("el tipo `{}`", s(t, "tag")), t, &t["fields"]);
    }
    for sc in ir["syscalls"].as_array().map(Vec::as_slice).unwrap_or(&[]) {
        check(format!("la syscall `{}`", s(sc, "name")), sc, &sc["params"]);
    }
}

/// Tipo Rust para un tipo del IR.
fn rust_ty(t: &Value) -> TokenStream {
    match s(t, "kind") {
        "void" => quote!(core::ffi::c_void),
        "int" => int_ty(i(t, "size"), t["signed"].as_bool().unwrap_or(false)),
        "float" => {
            if i(t, "size") == 4 {
                quote!(f32)
            } else {
                quote!(f64)
            }
        }
        "ptr" => {
            let inner = rust_ty(&t["pointee"]);
            if t["const"].as_bool().unwrap_or(false) {
                quote!(*const #inner)
            } else {
                quote!(*mut #inner)
            }
        }
        "funcptr" => quote!(*const core::ffi::c_void),
        "array" => {
            let elem = rust_ty(&t["elem"]);
            let n = lit(i(t, "count").max(0));
            quote!([#elem; #n])
        }
        "record" => {
            let tag = id(s(t, "tag"));
            quote!(#tag)
        }
        other => die(format!("tipo del IR no soportado: {other}")),
    }
}

/// El nombre de un campo: el del IR, o `_anon<k>` si es anónimo.
fn field_id(f: &Value, k: usize) -> proc_macro2::Ident {
    match s(f, "name") {
        "" => format_ident!("_anon{}", k),
        n => id(n),
    }
}

struct Out {
    /// La tabla de disponibilidad (disponibilidad.tsv): syscall → (desde, argumentos de sondeo).
    disp: BTreeMap<String, (String, String)>,
    disponible: Vec<TokenStream>,
    types: Vec<TokenStream>,
    raw: Vec<TokenStream>,
    owned: Vec<TokenStream>,
    opaque: usize,
    asserts: usize,
    owned_ok: Vec<String>,
    owned_skip: BTreeMap<String, String>,
}

fn emit_types(ir: &Value, o: &mut Out) {
    let types = ir["types"].as_array().unwrap_or_else(|| die("IR sin 'types'"));
    for t in types {
        let tag = id(s(t, "tag"));
        let cfg = cfg(&gate(t));
        let (size, align) = (i(t, "size"), i(t, "align"));
        let (size_l, align_l) = (lit(size), lit(align));
        let fields = t["fields"].as_array().cloned().unwrap_or_default();
        let has_bitfield = fields.iter().any(|f| !f["bit_width"].is_null());
        let mut docs = vec![doc(format!(
            "`{} {}` — {}:{}",
            s(t, "kind"),
            s(t, "tag"),
            s(t, "header"),
            i(t, "line")
        ))];
        if t["incomplete"].as_bool().unwrap_or(false) {
            // Sin layout conocido: tipo opaco de tamaño cero, sólo usable detrás de un puntero.
            o.opaque += 1;
            docs.push(doc(
                "Incompleto en el kernel (sólo declaración adelantada): usar detrás de un puntero.",
            ));
            o.types.push(quote! {
                #(#docs)*
                #cfg
                #[repr(C)]
                pub struct #tag { _opaque: [u8; 0] }
            });
            continue;
        }
        let packed = t["packed"].as_bool().unwrap_or(false);
        if !t["uapi"].as_bool().unwrap_or(true) {
            docs.push(doc("OJO: no está en include/uapi; `headers_install` no la exporta."));
        }
        // Rust no tiene bitfields, y no admite packed + align > 1 juntos: opaco con el tamaño y la alineación exactos.
        let opaque_why = if has_bitfield {
            Some("tiene bitfields")
        } else if packed && align > 1 {
            Some("packed con alineación > 1")
        } else {
            None
        };
        if let Some(why) = opaque_why {
            o.opaque += 1;
            docs.push(doc(format!("Opaco: {why}.")));
            o.types.push(quote! {
                #(#docs)*
                #cfg
                #[repr(C, align(#align_l))]
                #[derive(Copy, Clone)]
                pub struct #tag { _opaque: [u8; #size_l] }
            });
        } else {
            let repr = if packed {
                quote!(C, packed)
            } else {
                quote!(C, align(#align_l))
            };
            let names: Vec<_> = fields.iter().enumerate().map(|(k, f)| field_id(f, k)).collect();
            let tys: Vec<_> = fields.iter().map(|f| rust_ty(&f["type"])).collect();
            let item = if s(t, "kind") == "union" {
                quote!(pub union #tag { #(pub #names: #tys,)* })
            } else {
                quote!(pub struct #tag { #(pub #names: #tys,)* })
            };
            o.types.push(quote! {
                #(#docs)*
                #cfg
                #[repr(#repr)]
                #[derive(Copy, Clone)]
                #item
            });
            for (f, name) in fields.iter().zip(&names) {
                let off = i(f, "offset_bits");
                if off % 8 != 0 {
                    die(format!("{tag}.{name}: offset no alineado a byte sin ser bitfield"));
                }
                let off = lit(off / 8);
                o.types.push(quote! {
                    #cfg
                    const _: () = assert!(core::mem::offset_of!(#tag, #name) == #off);
                });
                o.asserts += 1;
            }
        }
        o.types.push(quote! {
            #cfg
            const _: () = assert!(core::mem::size_of::<#tag>() == #size_l);
            #cfg
            const _: () = assert!(core::mem::align_of::<#tag>() == #align_l);
        });
        o.asserts += 2;
    }
}

fn flags(p: &Value) -> Vec<&str> {
    p["flags"]
        .as_array()
        .map(|a| a.iter().filter_map(Value::as_str).collect())
        .unwrap_or_default()
}

/// `Read_write` → `ReadWrite`: el nombre de la prueba de disponibilidad de una syscall.
fn camel(name: &str) -> String {
    name.split('_')
        .map(|w| {
            let mut c = w.chars();
            c.next()
                .map(|f| f.to_ascii_uppercase().to_string() + c.as_str())
                .unwrap_or_default()
        })
        .collect()
}

fn emit_syscalls(ir: &Value, o: &mut Out) {
    let sys = ir["syscalls"].as_array().unwrap_or_else(|| die("IR sin 'syscalls'"));
    for sc in sys {
        let name = s(sc, "name");
        let fname = id(name);
        let nr = i(sc, "nr");
        let nr_l = lit(nr);
        let noreturn = sc["noreturn"].as_bool().unwrap_or(false);
        let new_fd = sc["returns"]["new_fd"].as_bool().unwrap_or(false);
        let params = sc["params"].as_array().cloned().unwrap_or_default();
        let src = &sc["source"];
        let cfg = cfg(&gate(sc));
        let n = params.len();
        let sysn = format_ident!("syscall{}", n);

        // ── raw ──
        let mut docs = vec![doc(format!(
            "`{name}` — {}:{} — nr {nr}",
            s(src, "file"),
            i(src, "line")
        ))];
        for p in &params {
            let fl = flags(p);
            let user = if p["type"]["user"].as_bool().unwrap_or(false) {
                ", __user"
            } else {
                ""
            };
            let fl = if fl.is_empty() {
                String::new()
            } else {
                format!(" [{}]", fl.join(", "))
            };
            docs.push(doc(format!("- `{}`: {}{user}{fl}", s(p, "name"), s(p, "direction"))));
        }
        if new_fd {
            docs.push(doc(format!(
                "- retorna: fd nuevo ({})",
                sc["returns"]["evidence"].as_str().unwrap_or("?")
            )));
        }
        let pnames: Vec<_> = params.iter().map(|p| id(s(p, "name"))).collect();
        let ptys: Vec<_> = params.iter().map(|p| rust_ty(&p["type"])).collect();
        let decl: Vec<TokenStream> = pnames.iter().zip(&ptys).map(|(n, t)| quote!(#n: #t)).collect();
        let args: Vec<TokenStream> = pnames.iter().map(|n| quote!(#n as usize)).collect();
        // El @available: una syscall posterior a la v4.0 se llama a través de su prueba (disponible.rs). La función
        // libre queda, deprecada, mientras los consumidores se pasan a la prueba.
        let mut deprecated = quote!();
        if let Some((desde, sondeo)) = o.disp.get(name).cloned() {
            let tipo_s = camel(name);
            let tipo = id(&tipo_s);
            let note = format!("desde Linux {desde}: llamala con su prueba, midland_uapi::disponible::{tipo_s}");
            deprecated = quote!(#[deprecated(note = #note)]);
            let probe: Vec<TokenStream> = sondeo
                .split(',')
                .map(|a| {
                    a.trim().parse().unwrap_or_else(|e| {
                        die(format!(
                            "disponibilidad.tsv: el sondeo de {name} tiene un argumento inválido `{a}`: {e}"
                        ))
                    })
                })
                .collect();
            if probe.len() != n {
                die(format!(
                    "disponibilidad.tsv: el sondeo de {name} tiene {} argumentos y la syscall {n}",
                    probe.len()
                ));
            }
            let (ma, mi) = desde
                .split_once('.')
                .and_then(|(a, b)| Some((a.parse::<u16>().ok()?, b.parse::<u16>().ok()?)))
                .unwrap_or_else(|| die(format!("disponibilidad.tsv: versión inválida '{desde}' en {name}")));
            let (ma, mi) = (Literal::u16_unsuffixed(ma), Literal::u16_unsuffixed(mi));
            let d1 = doc(format!(
                "`{name}` (nr {nr}): desde Linux {desde}. Sólo se obtiene con [`{tipo_s}::sondear`], así no se puede llamar en un kernel"
            ));
            let d2 = doc("que no la tiene.");
            let d3 = doc(format!(
                "Llama `{name}` con argumentos inválidos y sin efectos ({sondeo}): `ENOSYS` es que el kernel no la tiene."
            ));
            o.disponible.push(quote! {
                #d1
                #d2
                #cfg
                #[derive(Clone, Copy, Debug)]
                pub struct #tipo(());

                #cfg
                impl #tipo {
                    pub const DESDE: Version = Version { mayor: #ma, menor: #mi };

                    #d3
                    pub fn sondear() -> Option<Self> {
                        let r = unsafe { #sysn(#nr_l #(, #probe)*) } as isize;
                        if r == -ENOSYS { None } else { Some(Self(())) }
                    }

                    #[inline(always)]
                    pub unsafe fn #fname(self #(, #decl)*) -> isize {
                        unsafe { #sysn(#nr_l #(, #args)*) as isize }
                    }
                }
            });
        }
        if noreturn {
            o.raw.push(quote! {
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
            });
        } else {
            o.raw.push(quote! {
                #(#docs)*
                #deprecated
                #cfg
                #[inline(always)]
                pub unsafe fn #fname(#(#decl),*) -> isize {
                    unsafe { #sysn(#nr_l #(, #args)*) as isize }
                }
            });
        }

        // ── owned ──
        if let Some(why) = needs_design(name) {
            o.owned_skip.insert(name.into(), format!("diseño a mano: {why}"));
            continue;
        }
        let mut odecl = Vec::new();
        let mut ocall = Vec::new();
        let mut skip = None;
        for (p, (pn, raw_ty)) in params.iter().zip(pnames.iter().zip(&ptys)) {
            let ty = &p["type"];
            let fl = flags(p);
            if fl.contains(&"hidden_ptr") {
                skip = Some(format!("`{pn}` es un entero que el kernel usa como puntero"));
                break;
            }
            if fl.contains(&"fd_consume") {
                odecl.push(quote!(#pn: OwnedFd));
                ocall.push(quote!(#pn.into_raw() as #raw_ty));
            } else if fl.contains(&"fd_borrow") {
                odecl.push(quote!(#pn: BorrowedFd<'_>));
                ocall.push(quote!(#pn.as_raw() as #raw_ty));
            } else if s(ty, "kind") == "ptr" {
                let string_in =
                    fl.contains(&"string") && ty["const"].as_bool().unwrap_or(false) && s(p, "direction") == "in";
                if string_in {
                    odecl.push(quote!(#pn: &core::ffi::CStr));
                    ocall.push(quote!(#pn.as_ptr() as #raw_ty));
                } else {
                    skip = Some(format!(
                        "`{pn}` es un puntero sin semántica de recurso todavía ({})",
                        s(p, "direction")
                    ));
                    break;
                }
            } else {
                odecl.push(quote!(#pn: #raw_ty));
                ocall.push(quote!(#pn));
            }
        }
        if let Some(why) = skip {
            o.owned_skip.insert(name.into(), why);
            continue;
        }
        let call = quote!(raw::#fname(#(#ocall),*));
        let d = doc(format!("`{name}` — derivado de {}:{}", s(src, "file"), i(src, "line")));
        if noreturn {
            o.owned.push(quote! {
                #d
                #cfg
                pub fn #fname(#(#odecl),*) -> ! {
                    unsafe { #call }
                }
            });
        } else if new_fd {
            let safety = doc("El IR dice que esta syscall crea un fd nuevo y el retorno es su número.");
            o.owned.push(quote! {
                #d
                #safety
                #cfg
                pub fn #fname(#(#odecl),*) -> Result<OwnedFd, Errno> {
                    let fd = check(unsafe { #call })?;
                    Ok(unsafe { OwnedFd::from_raw(fd as i32) })
                }
            });
        } else {
            o.owned.push(quote! {
                #d
                #cfg
                pub fn #fname(#(#odecl),*) -> Result<usize, Errno> {
                    check(unsafe { #call })
                }
            });
        }
        o.owned_ok.push(name.into());
    }
}

// ── constantes e ioctls ──────────────────────────────────────────────────────

fn emit_consts(ir: &Value) -> (String, usize) {
    let mut seen = BTreeSet::new();
    let consts = ir["constants"].as_array().map(Vec::as_slice).unwrap_or(&[]);
    let mut items = Vec::new();
    for c in consts {
        let name = s(c, "name");
        if !seen.insert(name.to_string()) {
            die(format!("constante duplicada en el IR: {name}"));
        }
        let (ty, val) = match (c["value"].as_i64(), c["value"].as_u64()) {
            (Some(v), _) if v < 0 => {
                let abs = Literal::u64_unsuffixed(v.unsigned_abs());
                (
                    if v >= i32::MIN as i64 { quote!(i32) } else { quote!(i64) },
                    quote!(-#abs),
                )
            }
            (_, Some(v)) => {
                let l = Literal::u64_unsuffixed(v);
                (if v <= u32::MAX as u64 { quote!(u32) } else { quote!(u64) }, quote!(#l))
            }
            _ => die(format!(
                "constante {name}: 'value' no es un entero de 64 bits: {}",
                c["value"]
            )),
        };
        let d = doc(format!("`{}` — {}:{}", s(c, "c"), s(c, "header"), i(c, "line")));
        let cfg = cfg(&gate(c));
        let n = id(name);
        items.push(quote! {
            #d
            #cfg
            pub const #n: #ty = #val;
        });
    }
    let h1 = doc_mod("GENERADO por midland-uapi-rust desde UAPI.merged.json. No editar.");
    let h2 =
        doc_mod("Un `#define` entero de los headers de los manifiestos por constante, con el valor que calculó clang.");
    let h3 = doc_mod("El tipo es el menor de u32/i32/u64/i64 que lo representa.");
    let file = quote! {
        #h1
        #h2
        #h3
        #![allow(non_upper_case_globals, non_snake_case)]
        #(#items)*
    };
    (render("consts.rs", file), consts.len())
}

/// Traduce un árbol de expresión del IR a Rust sobre `u32`. Los parámetros son `u32`.
fn expr(e: &Value, ctx: &str) -> TokenStream {
    if let Some(n) = e.get("int") {
        return match (n.as_i64(), n.as_u64()) {
            (_, Some(v)) if v <= u32::MAX as u64 => {
                let l = Literal::u32_unsuffixed(v as u32);
                quote!(#l)
            }
            _ => die(format!("{ctx}: literal fuera de u32: {n}")),
        };
    }
    if let Some(p) = e.get("param") {
        let p = id(p.as_str().unwrap_or_else(|| die(format!("{ctx}: param inválido"))));
        return quote!(#p);
    }
    let op = s(e, "op");
    if e.get("a").is_some() {
        let a = expr(&e["a"], ctx);
        return match op {
            "~" => quote!((!#a)),
            "!" => quote!(((#a == 0) as u32)),
            "+" => a,
            _ => die(format!("{ctx}: operador unario '{op}' no soportado sobre u32")),
        };
    }
    let (l, r) = (expr(&e["l"], ctx), expr(&e["r"], ctx));
    let opt: TokenStream = match op {
        "+" | "-" | "*" | "/" | "%" | "<<" | ">>" | "&" | "|" | "^" | "==" | "!=" | "<" | "<=" | ">" | ">=" => op
            .parse()
            .unwrap_or_else(|e| die(format!("{ctx}: operador '{op}': {e}"))),
        "&&" => return quote!((((#l) != 0 && (#r) != 0) as u32)),
        "||" => return quote!((((#l) != 0 || (#r) != 0) as u32)),
        _ => die(format!("{ctx}: operador '{op}' no soportado")),
    };
    match op {
        "==" | "!=" | "<" | "<=" | ">" | ">=" => quote!(((#l #opt #r) as u32)),
        _ => quote!((#l #opt #r)),
    }
}

/// Saca el par de paréntesis que envuelve toda la expresión (rustc avisa `unused_parens`).
fn unparen(e: TokenStream) -> TokenStream {
    let mut it = e.clone().into_iter();
    match (it.next(), it.next()) {
        (Some(proc_macro2::TokenTree::Group(g)), None) if g.delimiter() == proc_macro2::Delimiter::Parenthesis => {
            g.stream()
        }
        _ => e,
    }
}

fn emit_ioctls(ir: &Value) -> (String, usize) {
    let consts = ir["constants"].as_array().map(Vec::as_slice).unwrap_or(&[]);
    for need in ["_IOC_NRSHIFT", "_IOC_TYPESHIFT", "_IOC_SIZESHIFT", "_IOC_DIRSHIFT"] {
        // `_IOC` va sin cfg: sus constantes tienen que ser de la base.
        if !consts.iter().any(|c| c["name"] == need && gate(c).is_empty()) {
            die(format!(
                "falta la constante {need}: el manifiesto tiene que pedir `header include/uapi/asm-generic/ioctl.h`"
            ));
        }
    }
    // Los tipos emitidos, con sus features: un ioctl usa `size_of` sólo si el tipo existe cada vez
    // que existe el ioctl (ver `visible`); si no, el tamaño va como número, igual que sin el tipo.
    let emitted: BTreeMap<&str, Vec<&str>> = ir["types"]
        .as_array()
        .map(Vec::as_slice)
        .unwrap_or(&[])
        .iter()
        .filter_map(|t| t["tag"].as_str().map(|g| (g, gate(t))))
        .collect();
    let ios = ir["ioctls"].as_array().map(Vec::as_slice).unwrap_or(&[]);
    let mut seen = BTreeSet::new();
    let mut items = Vec::new();
    for io in ios {
        let name = s(io, "name");
        if name == "_IOC" || !seen.insert(name.to_string()) {
            die(format!("ioctl duplicado o con nombre reservado: {name}"));
        }
        let ctx = format!("ioctl {name}");
        let ig = gate(io);
        let cfg = cfg(&ig);
        let params: Vec<_> = io["params"]
            .as_array()
            .map(Vec::as_slice)
            .unwrap_or(&[])
            .iter()
            .filter_map(Value::as_str)
            .map(id)
            .collect();
        let (dir, ty, nr) = (
            unparen(expr(&io["dir"], &ctx)),
            unparen(expr(&io["type"], &ctx)),
            unparen(expr(&io["nr"], &ctx)),
        );
        let arg = &io["arg"];
        let mut docs = vec![doc(format!("`{}` — {}:{}", s(io, "c"), s(io, "header"), i(io, "line")))];
        let size = if io["size"].get("int").is_some() && !arg.is_null() {
            match arg["record"].as_str() {
                Some(r) if emitted.get(r).is_some_and(|tg| visible(tg, &ig)) => {
                    docs.push(doc(format!("Argumento: `{}`.", s(arg, "c"))));
                    let r = id(r);
                    quote!(core::mem::size_of::<crate::types::#r>() as u32)
                }
                _ => {
                    docs.push(doc(format!(
                        "Argumento: `{}` ({} bytes; el tipo no se emite, el tamaño va como número).",
                        s(arg, "c"),
                        i(arg, "size")
                    )));
                    expr(&io["size"], &ctx)
                }
            }
        } else {
            if !arg.is_null() {
                docs.push(doc(format!("Argumento: `{}`.", s(arg, "c"))));
            }
            unparen(expr(&io["size"], &ctx))
        };
        let n = id(name);
        let body = quote!(_IOC(#dir, #ty, #nr, #size));
        if params.is_empty() {
            items.push(quote! {
                #(#docs)*
                #cfg
                pub const #n: u32 = #body;
            });
        } else {
            items.push(quote! {
                #(#docs)*
                #cfg
                pub const fn #n(#(#params: u32),*) -> u32 {
                    #body
                }
            });
        }
    }
    let h1 = doc_mod("GENERADO por midland-uapi-rust desde UAPI.merged.json. No editar.");
    let h2 = doc_mod("Números de ioctl. La codificación (`_IOC`) sale de las constantes generadas de");
    let h3 = doc_mod("include/uapi/asm-generic/ioctl.h; los tamaños de los argumentos que son tipos");
    let h4 = doc_mod("emitidos se calculan con `size_of`, así que quedan atados al layout verificado.");
    let d_ioc = doc("`_IOC(dir, type, nr, size)` del kernel.");
    let file = quote! {
        #h1
        #h2
        #h3
        #h4
        #![allow(non_upper_case_globals, non_snake_case)]

        #d_ioc
        pub const fn _IOC(dir: u32, ty: u32, nr: u32, size: u32) -> u32 {
            (dir << crate::consts::_IOC_DIRSHIFT)
                | (ty << crate::consts::_IOC_TYPESHIFT)
                | (nr << crate::consts::_IOC_NRSHIFT)
                | (size << crate::consts::_IOC_SIZESHIFT)
        }

        #(#items)*
    };
    (render("ioctl.rs", file), ios.len())
}

/// Las plantillas escritas a mano: se validan como Rust (syn) y se copian tal cual, con sus comentarios.
fn template(what: &str, src: &str) -> String {
    syn::parse_file(src).unwrap_or_else(|e| die(format!("{what}: la plantilla no es Rust válido: {e}")));
    src.to_string()
}

fn main() -> ExitCode {
    let args: Vec<String> = env::args().collect();
    if args.len() != 3 && args.len() != 4 {
        eprintln!("uso: midland-uapi-rust UAPI.merged.json DIR_DEL_CRATE [disponibilidad.tsv]");
        return ExitCode::from(2);
    }
    let ir: Value =
        serde_json::from_str(&fs::read_to_string(&args[1]).unwrap_or_else(|e| die(format!("{}: {e}", args[1]))))
            .unwrap_or_else(|e| die(format!("IR inválido: {e}")));
    if ir["schema"] != "midland-uapi/1" {
        die(format!("schema del IR no soportado: {}", ir["schema"]));
    }
    check_gates(&ir);
    // La semántica de fd que la capa Rust da por buena: estas syscalls devuelven un fd nuevo o un error, y el crate
    // tiene que darlas como OwnedFd (epoll_create* devuelve el error en un campo, FD_PREPARE del kernel 7.x: doc 12).
    if let Some(sys) = ir["syscalls"].as_array() {
        let malas: Vec<&str> = [
            "openat",
            "epoll_create",
            "epoll_create1",
            "inotify_init",
            "inotify_init1",
        ]
        .into_iter()
        .filter(|n| {
            sys.iter()
                .any(|sc| sc["name"] == *n && !sc["returns"]["new_fd"].as_bool().unwrap_or(false))
        })
        .collect();
        if !malas.is_empty() {
            die(format!("el IR no marca new_fd en: {}", malas.join(", ")));
        }
    }
    let close_nr = ir["syscalls"]
        .as_array()
        .and_then(|a| a.iter().find(|s| s["name"] == "close" && gate(s).is_empty()))
        .map(|s| i(s, "nr"))
        .unwrap_or_else(|| die("OwnedFd necesita `close` en el IR (procesá fs/open.c)"));

    let mut disp = BTreeMap::new();
    let mut desde_items = Vec::new();
    if let Some(t) = args.get(3) {
        for l in fs::read_to_string(t)
            .unwrap_or_else(|e| die(format!("{t}: {e}")))
            .lines()
        {
            if l.starts_with('#') || l.trim().is_empty() {
                continue;
            }
            let c: Vec<&str> = l.split('\t').collect();
            if c.len() != 4 {
                die(format!("{t}: línea con {} columnas: {l}", c.len()));
            }
            let (ma, mi) = c[2]
                .split_once('.')
                .and_then(|(a, b)| Some((a.parse::<u16>().ok()?, b.parse::<u16>().ok()?)))
                .unwrap_or_else(|| die(format!("{t}: versión inválida en: {l}")));
            match c[0] {
                "syscall" => {
                    disp.insert(c[1].to_string(), (c[2].to_string(), c[3].to_string()));
                }
                "item" => {
                    let n = id(c[1]);
                    let (ma, mi) = (Literal::u16_unsuffixed(ma), Literal::u16_unsuffixed(mi));
                    desde_items.push(quote!(pub const #n: Version = Version { mayor: #ma, menor: #mi };));
                }
                x => die(format!("{t}: clase desconocida '{x}'")),
            }
        }
    }
    let mut o = Out {
        disp: disp.clone(),
        disponible: Vec::new(),
        types: Vec::new(),
        raw: Vec::new(),
        owned: Vec::new(),
        opaque: 0,
        asserts: 0,
        owned_ok: Vec::new(),
        owned_skip: BTreeMap::new(),
    };
    emit_types(&ir, &mut o);
    emit_syscalls(&ir, &mut o);
    for k in disp.keys() {
        if !ir["syscalls"]
            .as_array()
            .is_some_and(|a| a.iter().any(|sc| sc["name"] == k.as_str()))
        {
            die(format!(
                "disponibilidad.tsv nombra la syscall {k}, que no está en el IR"
            ));
        }
    }
    let gen_h = doc_mod("GENERADO por midland-uapi-rust desde UAPI.merged.json. No editar.");

    let types_rs = {
        let h = doc_mod("Cada tipo lleva asserts de layout contra lo que calculó clang al compilar el kernel.");
        let items = &o.types;
        render(
            "types.rs",
            quote! {
                #gen_h
                #h
                #![allow(non_camel_case_types, non_snake_case, dead_code)]
                #(#items)*
            },
        )
    };
    let raw_rs = {
        let h1 = doc_mod("Syscalls crudas con los tipos del kernel. Devuelven el valor del kernel sin tocar:");
        let h2 = doc_mod(">= 0 éxito, [-4095, -1] es -errno.");
        let items = &o.raw;
        render(
            "raw.rs",
            quote! {
                #gen_h
                #h1
                #h2
                #![allow(clippy::missing_safety_doc)]
                #[allow(unused_imports)]
                use crate::types::*;
                use crate::arch::*;
                #(#items)*
            },
        )
    };
    let owned_rs = {
        let h1 = doc_mod("Wrappers con ownership, derivados de la semántica que el extractor sacó de los");
        let h2 = doc_mod("cuerpos del kernel (crea / presta / consume fd, string de entrada).");
        let items = &o.owned;
        render(
            "owned.rs",
            quote! {
                #gen_h
                #h1
                #h2
                #![allow(deprecated)]
                #[allow(unused_imports)]
                use crate::fd::{check, BorrowedFd, Errno, OwnedFd};
                use crate::raw;
                #(#items)*
            },
        )
    };
    let disponible_rs = {
        let h0 = doc_mod("GENERADO por midland-uapi-rust desde UAPI.merged.json y disponibilidad.tsv. No editar.");
        let h1 = doc_mod(
            "El @available de Midland: lo que el kernel tiene que entender y entró después de la v4.0 (lo mínimo que",
        );
        let h2 = doc_mod(
            "soporta Midland). Una syscall así se llama con su prueba, que sólo da `sondear` si el kernel la tiene.",
        );
        let dv = doc("Una versión del kernel de Linux.");
        let dd1 = doc(
            "Desde qué versión existe cada ioctl, flag o comando que Midland le pasa al kernel. Por ahora es dato: no hay",
        );
        let dd2 = doc("sondeo genérico para un ioctl (pide su dispositivo).");
        let items = &o.disponible;
        render(
            "disponible.rs",
            quote! {
                #h0
                #h1
                #h2
                #![allow(clippy::missing_safety_doc)]
                #[allow(unused_imports)]
                use crate::types::*;
                #[allow(unused_imports)]
                use crate::arch::*;

                #dv
                #[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
                pub struct Version {
                    pub mayor: u16,
                    pub menor: u16,
                }

                const ENOSYS: isize = 38;

                #(#items)*

                #dd1
                #dd2
                pub mod desde {
                    use super::Version;
                    #(#desde_items)*
                }
            },
        )
    };
    let (consts_rs, nconsts) = emit_consts(&ir);
    let (ioctl_rs, nioctls) = emit_ioctls(&ir);

    let dir = PathBuf::from(&args[2]);
    let srcd = dir.join("src");
    fs::create_dir_all(&srcd).unwrap_or_else(|e| die(e.to_string()));
    let rev = ir["kernel"]["rev"].as_str().unwrap_or("?");
    let msha = match ir["manifest"]["sha256"].as_str() {
        Some(h) => quote!(Some(#h)),
        None => quote!(None),
    };
    // Las features del IR: `[features]` en el Cargo.toml y el SHA-256 de cada manifiesto en lib.rs, bajo su cfg. Sin
    // features (el IR de un solo manifiesto) no se agrega nada.
    let features = ir["features"].as_array().map(Vec::as_slice).unwrap_or(&[]);
    let mut feat_lib = Vec::new();
    let mut feat_toml = String::new();
    for f in features {
        let name = s(f, "name");
        let sha = s(&f["manifest"], "sha256");
        let file = std::path::Path::new(s(&f["manifest"], "path"))
            .file_name()
            .and_then(|n| n.to_str())
            .unwrap_or("?");
        let d = doc(format!("SHA-256 del manifiesto de la feature `{name}` ({file})."));
        let cfg = cfg(&[name]);
        let c = format_ident!("MANIFEST_SHA256_{}", name.to_uppercase());
        feat_lib.push(quote! {
            #d
            #cfg
            pub const #c: &str = #sha;
        });
        feat_toml.push_str(&format!("{name} = []\n"));
    }
    if !features.is_empty() {
        feat_toml = format!(
            "\n# Una por manifiesto además del base: lo que sólo pide ese manifiesto va bajo su cfg.\n[features]\n{feat_toml}"
        );
    }
    let lib_rs = {
        let h1 = doc_mod(format!(
            "midland-uapi — GENERADO desde UAPI.merged.json (kernel {rev}, {}). No editar.",
            s(&ir["kernel"], "arch")
        ));
        let h2 = doc_mod("Sin libc y sin std: habla con el kernel con la instrucción `syscall`.");
        let dr =
            doc("Revisión del kernel de la que salen estos tipos y constantes (cimiento del futuro `@available`).");
        let dm = doc("SHA-256 del manifiesto que acotó la extracción; `None` si se extrajo sin manifiesto.");
        let dn = doc("Números de syscall que usa el código escrito a mano (fd.rs).");
        let close_nr = Literal::u64_unsuffixed(close_nr as u64);
        render(
            "lib.rs",
            quote! {
                #h1
                #h2
                #![no_std]

                pub mod arch;
                pub mod consts;
                pub mod disponible;
                pub mod fd;
                pub mod ioctl;
                pub mod owned;
                pub mod raw;
                pub mod types;

                #dr
                pub const KERNEL_REV: &str = #rev;
                #dm
                pub const MANIFEST_SHA256: Option<&str> = #msha;
                #(#feat_lib)*

                #dn
                pub(crate) mod nr {
                    pub const CLOSE: usize = #close_nr;
                }
            },
        )
    };
    // La versión de midland-uapi tiene una sola fuente: VERSION, en la raíz del repo. Los metadatos son los que crates.io
    // pide para publicar. Es TOML, no Rust: va como texto.
    let version = include_str!(concat!(env!("CARGO_MANIFEST_DIR"), "/../VERSION")).trim();
    let cargo = format!(
        "[package]\nname = \"midland-uapi\"\nversion = \"{version}\"\nedition = \"2024\"\n\
         description = \"La UAPI del kernel de Linux para Midland: syscalls, ioctls, constantes y layouts, no_std y sin libc\"\n\
         license = \"MPL-2.0\"\nrepository = \"https://github.com/midlanx/core-uapi\"\n\
         keywords = [\"linux\", \"kernel\", \"uapi\", \"syscall\", \"no-std\"]\n\
         categories = [\"os::linux-apis\", \"no-std\", \"external-ffi-bindings\"]\n\
         \n[lib]\npath = \"src/lib.rs\"\n{feat_toml}"
    );
    fs::write(dir.join("Cargo.toml"), cargo).unwrap_or_else(|e| die(e.to_string()));
    for (p, c) in [
        ("lib.rs", lib_rs),
        ("arch.rs", template("arch.rs", ARCH_RS)),
        ("fd.rs", template("fd.rs", FD_RS)),
        ("consts.rs", consts_rs),
        ("ioctl.rs", ioctl_rs),
        ("types.rs", types_rs),
        ("raw.rs", raw_rs),
        ("owned.rs", owned_rs),
        ("disponible.rs", disponible_rs),
    ] {
        fs::write(srcd.join(p), c).unwrap_or_else(|e| die(e.to_string()));
    }

    let nsys = ir["syscalls"].as_array().map_or(0, Vec::len);
    let ntypes = ir["types"].as_array().map_or(0, Vec::len);
    let mut coverage = serde_json::json!({
        "kernel": ir["kernel"],
        "syscalls": nsys, "types": ntypes, "opaque_types": o.opaque, "layout_asserts": o.asserts,
        "owned": o.owned_ok, "owned_skipped": o.owned_skip,
        "constants": nconsts, "ioctls": nioctls,
        "skipped_macros": ir["coverage"]["skipped_macros"].as_array().map_or(0, Vec::len),
        "manifest": ir["manifest"],
    });
    if !features.is_empty() {
        let per: Vec<Value> = features
            .iter()
            .map(|f| {
                let name = s(f, "name");
                let only = |sec: &str| {
                    ir[sec]
                        .as_array()
                        .map_or(0, |a| a.iter().filter(|x| gate(x).contains(&name)).count())
                };
                serde_json::json!({"name": name, "manifest": f["manifest"], "items": f["items"],
                    "gated": {"syscalls": only("syscalls"), "types": only("types"), "constants": only("constants"), "ioctls": only("ioctls")}})
            })
            .collect();
        coverage["features"] = Value::Array(per);
    }
    fs::write(
        dir.join("COVERAGE.json"),
        serde_json::to_string_pretty(&coverage).unwrap(),
    )
    .unwrap_or_else(|e| die(e.to_string()));
    println!("==> crate en {}", dir.display());
    println!(
        "    tipos: {ntypes} ({} opacos) · asserts de layout: {}",
        o.opaque, o.asserts
    );
    println!(
        "    raw: {nsys} syscalls · owned: {} con tipos de recurso · {} sin semántica suficiente",
        o.owned_ok.len(),
        o.owned_skip.len()
    );
    println!("    constantes: {nconsts} · ioctls: {nioctls}");
    println!("    owned: {}", o.owned_ok.join(" "));
    ExitCode::SUCCESS
}
