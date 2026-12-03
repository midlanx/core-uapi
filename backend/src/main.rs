//! midland-uapi-rust — backend del generador.
//!
//! Lee UAPI.json (el IR que emite el extractor en C) y escribe un crate `no_std`:
//! - types.rs: structs/unions `repr(C)` con asserts de layout en tiempo de compilación
//!   contra los offsets que calculó Clang. Si no coinciden, no compila.
//! - raw.rs: una `unsafe fn` por syscall, con los tipos del kernel.
//! - owned.rs: wrappers tipados a partir de la semántica del IR (crea/presta/consume fd,
//!   string de entrada). Solo se emite cuando cada parámetro tiene semántica.
//! - consts.rs: una `pub const` por `#define` entero de los headers del manifiesto.
//! - ioctl.rs: `_IOC` y una const (o `const fn`, si la macro lleva parámetros) por ioctl.
//! - disponible.rs: el @available (manifest/disponibilidad.tsv).
//!
//! No lee C: lee nuestro IR.

use serde_json::Value;
use std::collections::BTreeMap;
use std::fmt::Write as _;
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
use ident::ident;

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

fn int_ty(size: i64, signed: bool) -> &'static str {
    match (size, signed) {
        (1, true) => "i8",
        (1, false) => "u8",
        (2, true) => "i16",
        (2, false) => "u16",
        (4, true) => "i32",
        (4, false) => "u32",
        (8, true) => "i64",
        (8, false) => "u64",
        (16, true) => "i128",
        (16, false) => "u128",
        _ => die(format!("entero de {size} bytes")),
    }
}

// ── features de Cargo ────────────────────────────────────────────────────────
// Un IR juntado (midland-uapi-merge) marca cada ítem con `gate`: las features que lo habilitan.
// Vacío o ausente (el IR de un solo manifiesto) = la base, sin `cfg`.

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

/// La línea `#[cfg(...)]` (con su salto) que va antes de cada ítem con gate; nada para la base.
fn cfg_line(g: &[&str]) -> String {
    match g {
        [] => String::new(),
        [f] => format!("#[cfg(feature = \"{f}\")]\n"),
        fs => format!(
            "#[cfg(any({}))]\n",
            fs.iter()
                .map(|f| format!("feature = \"{f}\""))
                .collect::<Vec<_>>()
                .join(", ")
        ),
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
fn rust_ty(t: &Value) -> String {
    match s(t, "kind") {
        "void" => "core::ffi::c_void".into(),
        "int" => int_ty(i(t, "size"), t["signed"].as_bool().unwrap_or(false)).into(),
        "float" => {
            if i(t, "size") == 4 {
                "f32".into()
            } else {
                "f64".into()
            }
        }
        "ptr" => {
            let m = if t["const"].as_bool().unwrap_or(false) {
                "const"
            } else {
                "mut"
            };
            format!("*{m} {}", rust_ty(&t["pointee"]))
        }
        "funcptr" => "*const core::ffi::c_void".into(),
        "array" => {
            let n = i(t, "count");
            format!("[{}; {}]", rust_ty(&t["elem"]), if n < 0 { 0 } else { n })
        }
        "record" => ident(s(t, "tag")),
        other => die(format!("tipo del IR no soportado: {other}")),
    }
}

struct Out {
    /// La tabla de disponibilidad (manifest/disponibilidad.tsv): syscall → (desde, argumentos de sondeo).
    disp: BTreeMap<String, (String, String)>,
    disponible: String,
    types: String,
    raw: String,
    owned: String,
    opaque: usize,
    asserts: usize,
    owned_ok: Vec<String>,
    owned_skip: BTreeMap<String, String>,
}

fn emit_types(ir: &Value, o: &mut Out) {
    let types = ir["types"].as_array().unwrap_or_else(|| die("IR sin 'types'"));
    o.types.push_str(
        "//! GENERADO por midland-uapi-rust desde UAPI.json. No editar.\n\
         //! Cada tipo lleva asserts de layout contra lo que calculó Clang al compilar el kernel.\n\
         #![allow(non_camel_case_types, non_snake_case, dead_code)]\n\n",
    );
    for t in types {
        let tag = ident(s(t, "tag"));
        let cfg = cfg_line(&gate(t));
        let (size, align) = (i(t, "size"), i(t, "align"));
        let fields = t["fields"].as_array().cloned().unwrap_or_default();
        let has_bitfield = fields.iter().any(|f| !f["bit_width"].is_null());
        let _ = writeln!(
            o.types,
            "/// `{} {}` — {}:{}",
            s(t, "kind"),
            s(t, "tag"),
            s(t, "header"),
            i(t, "line")
        );
        if t["incomplete"].as_bool().unwrap_or(false) {
            // Sin layout conocido: tipo opaco de tamaño cero, solo usable detrás de un puntero.
            o.opaque += 1;
            let _ = writeln!(
                o.types,
                "/// Incompleto en el kernel (solo declaración adelantada): usar detrás de un puntero.\n{cfg}#[repr(C)]\npub struct {tag} {{ _opaque: [u8; 0] }}\n"
            );
            continue;
        }
        let packed = t["packed"].as_bool().unwrap_or(false);
        if !t["uapi"].as_bool().unwrap_or(true) {
            let _ = writeln!(
                o.types,
                "/// OJO: no está en include/uapi; `headers_install` no la exporta."
            );
        }
        // Rust no tiene bitfields, y no admite packed + align > 1 juntos: opaco con el
        // tamaño y la alineación exactos.
        let opaque_why = if has_bitfield {
            Some("tiene bitfields")
        } else if packed && align > 1 {
            Some("packed con alineación > 1")
        } else {
            None
        };
        if let Some(why) = opaque_why {
            o.opaque += 1;
            let _ = writeln!(
                o.types,
                "/// Opaco: {why}.\n{cfg}#[repr(C, align({align}))]\n#[derive(Copy, Clone)]\npub struct {tag} {{ _opaque: [u8; {size}] }}"
            );
        } else {
            let kw = if s(t, "kind") == "union" { "union" } else { "struct" };
            let repr = if packed {
                "C, packed".to_string()
            } else {
                format!("C, align({align})")
            };
            let _ = writeln!(
                o.types,
                "{cfg}#[repr({repr})]\n#[derive(Copy, Clone)]\npub {kw} {tag} {{"
            );
            for (k, f) in fields.iter().enumerate() {
                let name = s(f, "name");
                let name = if name.is_empty() {
                    format!("_anon{k}")
                } else {
                    ident(name)
                };
                let _ = writeln!(o.types, "    pub {name}: {},", rust_ty(&f["type"]));
            }
            o.types.push_str("}\n");
            for (k, f) in fields.iter().enumerate() {
                let name = s(f, "name");
                let name = if name.is_empty() {
                    format!("_anon{k}")
                } else {
                    ident(name)
                };
                let off = i(f, "offset_bits");
                if off % 8 != 0 {
                    die(format!("{tag}.{name}: offset no alineado a byte sin ser bitfield"));
                }
                let _ = writeln!(
                    o.types,
                    "{cfg}const _: () = assert!(core::mem::offset_of!({tag}, {name}) == {});",
                    off / 8
                );
                o.asserts += 1;
            }
        }
        let _ = writeln!(
            o.types,
            "{cfg}const _: () = assert!(core::mem::size_of::<{tag}>() == {size});"
        );
        let _ = writeln!(
            o.types,
            "{cfg}const _: () = assert!(core::mem::align_of::<{tag}>() == {align});\n"
        );
        o.asserts += 2;
    }
}

fn flags(p: &Value) -> Vec<&str> {
    p["flags"]
        .as_array()
        .map(|a| a.iter().filter_map(Value::as_str).collect())
        .unwrap_or_default()
}

fn emit_syscalls(ir: &Value, o: &mut Out) {
    let sys = ir["syscalls"].as_array().unwrap_or_else(|| die("IR sin 'syscalls'"));
    o.raw.push_str(
        "//! GENERADO por midland-uapi-rust desde UAPI.json. No editar.\n\
         //! Syscalls crudas con los tipos del kernel. Devuelven el valor del kernel sin tocar:\n\
         //! >= 0 éxito, [-4095, -1] es -errno.\n\
         #![allow(clippy::missing_safety_doc)]\n\n#[allow(unused_imports)]\nuse crate::types::*;\nuse crate::arch::*;\n\n",
    );
    o.owned.push_str(
        "//! GENERADO por midland-uapi-rust desde UAPI.json. No editar.\n\
         //! Wrappers con ownership, derivados de la semántica que el extractor sacó de los\n\
         //! cuerpos del kernel (crea / presta / consume fd, string de entrada).\n#![allow(deprecated)]\n\n\
         #[allow(unused_imports)]\nuse crate::fd::{check, BorrowedFd, Errno, OwnedFd};\nuse crate::raw;\n\n",
    );

    for sc in sys {
        let name = s(sc, "name");
        let fname = ident(name);
        let nr = i(sc, "nr");
        let noreturn = sc["noreturn"].as_bool().unwrap_or(false);
        let new_fd = sc["returns"]["new_fd"].as_bool().unwrap_or(false);
        let params = sc["params"].as_array().cloned().unwrap_or_default();
        let src = &sc["source"];
        let cfg = cfg_line(&gate(sc));

        // ── raw ──
        let _ = writeln!(o.raw, "/// `{name}` — {}:{} — nr {nr}", s(src, "file"), i(src, "line"));
        for p in &params {
            let fl = flags(p);
            let user = if p["type"]["user"].as_bool().unwrap_or(false) {
                ", __user"
            } else {
                ""
            };
            let _ = writeln!(
                o.raw,
                "/// - `{}`: {}{user}{}",
                s(p, "name"),
                s(p, "direction"),
                if fl.is_empty() {
                    String::new()
                } else {
                    format!(" [{}]", fl.join(", "))
                }
            );
        }
        if new_fd {
            let _ = writeln!(
                o.raw,
                "/// - retorna: fd nuevo ({})",
                sc["returns"]["evidence"].as_str().unwrap_or("?")
            );
        }
        let decl: Vec<String> = params
            .iter()
            .map(|p| format!("{}: {}", ident(s(p, "name")), rust_ty(&p["type"])))
            .collect();
        let args: String = params
            .iter()
            .map(|p| format!(", {} as usize", ident(s(p, "name"))))
            .collect();
        let n = params.len();
        // El @available: una syscall posterior a la v4.0 se llama a través de su prueba (disponible.rs). La función
        // libre queda, deprecada, mientras los consumidores se pasan a la prueba.
        if let Some((desde, sondeo)) = o.disp.get(name).cloned() {
            let tipo: String = name
                .split('_')
                .map(|w| {
                    let mut c = w.chars();
                    c.next()
                        .map(|f| f.to_ascii_uppercase().to_string() + c.as_str())
                        .unwrap_or_default()
                })
                .collect();
            let _ = writeln!(
                o.raw,
                "#[deprecated(note = \"desde Linux {desde}: llamala con su prueba, midland_uapi::disponible::{tipo}\")]"
            );
            let probe: Vec<&str> = sondeo.split(',').collect();
            if probe.len() != n {
                die(format!(
                    "disponibilidad.tsv: el sondeo de {name} tiene {} argumentos y la syscall {n}",
                    probe.len()
                ));
            }
            let pargs: String = probe.iter().map(|a| format!(", {a}")).collect();
            let (ma, mi) = desde
                .split_once('.')
                .unwrap_or_else(|| die(format!("disponibilidad.tsv: versión inválida '{desde}' en {name}")));
            let _ = writeln!(
                o.disponible,
                "/// `{name}` (nr {nr}): desde Linux {desde}. Sólo se obtiene con [`{tipo}::sondear`], así no se puede llamar en un kernel\n\
                 /// que no la tiene.\n{cfg}#[derive(Clone, Copy, Debug)]\npub struct {tipo}(());\n\n{cfg}impl {tipo} {{\n    \
                 pub const DESDE: Version = Version {{ mayor: {ma}, menor: {mi} }};\n\n    \
                 /// Llama `{name}` con argumentos inválidos y sin efectos ({sondeo}): `ENOSYS` es que el kernel no la tiene.\n    \
                 pub fn sondear() -> Option<Self> {{\n        \
                 let r = unsafe {{ syscall{n}({nr}{pargs}) }} as isize;\n        \
                 if r == -ENOSYS {{ None }} else {{ Some(Self(())) }}\n    }}\n\n    \
                 #[inline(always)]\n    pub unsafe fn {fname}(self{}) -> isize {{\n        unsafe {{ syscall{n}({nr}{args}) as isize }}\n    }}\n}}\n",
                decl.iter().map(|d| format!(", {d}")).collect::<String>()
            );
        }
        if noreturn {
            let _ = writeln!(
                o.raw,
                "{cfg}#[inline(always)]\npub unsafe fn {fname}({}) -> ! {{\n    unsafe {{\n        syscall{n}({nr}{args});\n        core::hint::unreachable_unchecked()\n    }}\n}}\n",
                decl.join(", ")
            );
        } else {
            let _ = writeln!(
                o.raw,
                "{cfg}#[inline(always)]\npub unsafe fn {fname}({}) -> isize {{\n    unsafe {{ syscall{n}({nr}{args}) as isize }}\n}}\n",
                decl.join(", ")
            );
        }

        // ── owned ──
        if let Some(why) = needs_design(name) {
            o.owned_skip.insert(name.into(), format!("diseño a mano: {why}"));
            continue;
        }
        let mut odecl = Vec::new();
        let mut ocall = Vec::new();
        let mut skip = None;
        for p in &params {
            let pn = ident(s(p, "name"));
            let ty = &p["type"];
            let fl = flags(p);
            let raw_ty = rust_ty(ty);
            if fl.contains(&"hidden_ptr") {
                skip = Some(format!("`{pn}` es un entero que el kernel usa como puntero"));
                break;
            }
            if fl.contains(&"fd_consume") {
                odecl.push(format!("{pn}: OwnedFd"));
                ocall.push(format!("{pn}.into_raw() as {raw_ty}"));
            } else if fl.contains(&"fd_borrow") {
                odecl.push(format!("{pn}: BorrowedFd<'_>"));
                ocall.push(format!("{pn}.as_raw() as {raw_ty}"));
            } else if s(ty, "kind") == "ptr" {
                let string_in =
                    fl.contains(&"string") && ty["const"].as_bool().unwrap_or(false) && s(p, "direction") == "in";
                if string_in {
                    odecl.push(format!("{pn}: &core::ffi::CStr"));
                    ocall.push(format!("{pn}.as_ptr() as {raw_ty}"));
                } else {
                    skip = Some(format!(
                        "`{pn}` es un puntero sin semántica de recurso todavía ({})",
                        s(p, "direction")
                    ));
                    break;
                }
            } else {
                odecl.push(format!("{pn}: {raw_ty}"));
                ocall.push(pn.clone());
            }
        }
        if let Some(why) = skip {
            o.owned_skip.insert(name.into(), why);
            continue;
        }
        let call = format!("raw::{fname}({})", ocall.join(", "));
        // El doc y, si hay gate, su `cfg` (sin el salto final: lo pone cada plantilla de abajo).
        let doc = format!(
            "/// `{name}` — derivado de {}:{}{}",
            s(src, "file"),
            i(src, "line"),
            cfg.strip_suffix('\n').map(|c| format!("\n{c}")).unwrap_or_default()
        );
        if noreturn {
            let _ = writeln!(
                o.owned,
                "{doc}\npub fn {fname}({}) -> ! {{\n    unsafe {{ {call} }}\n}}\n",
                odecl.join(", ")
            );
        } else if new_fd {
            let _ = writeln!(
                o.owned,
                "{doc}\npub fn {fname}({}) -> Result<OwnedFd, Errno> {{\n    let fd = check(unsafe {{ {call} }})?;\n    // SAFETY: el IR dice que esta syscall crea un fd nuevo y el retorno es su número.\n    Ok(unsafe {{ OwnedFd::from_raw(fd as i32) }})\n}}\n",
                odecl.join(", ")
            );
        } else {
            let _ = writeln!(
                o.owned,
                "{doc}\npub fn {fname}({}) -> Result<usize, Errno> {{\n    check(unsafe {{ {call} }})\n}}\n",
                odecl.join(", ")
            );
        }
        o.owned_ok.push(name.into());
    }
}

// ── constantes e ioctls ──────────────────────────────────────────────────────

const GEN_HEADER: &str = "//! GENERADO por midland-uapi-rust desde UAPI.json. No editar.\n";

/// Una línea de doc con el cuerpo C, sin saltos de línea que rompan el comentario.
fn doc_c(c: &str) -> String {
    c.replace(['\n', '\r'], " ")
}

fn emit_consts(ir: &Value) -> (String, usize) {
    let mut out = String::from(GEN_HEADER);
    out.push_str(
        "//! Un `#define` entero de los headers del manifiesto por constante, con el valor que\n\
                  //! calculó clang. El tipo es el menor de u32/i32/u64/i64 que lo representa.\n\
                  #![allow(non_upper_case_globals, non_snake_case)]\n\n",
    );
    let mut seen = std::collections::BTreeSet::new();
    let consts = ir["constants"].as_array().map(Vec::as_slice).unwrap_or(&[]);
    for c in consts {
        let name = s(c, "name");
        if !seen.insert(name.to_string()) {
            die(format!("constante duplicada en el IR: {name}"));
        }
        let (ty, val) = match (c["value"].as_i64(), c["value"].as_u64()) {
            (Some(v), _) if v < 0 => (if v >= i32::MIN as i64 { "i32" } else { "i64" }, v.to_string()),
            (_, Some(v)) => (if v <= u32::MAX as u64 { "u32" } else { "u64" }, v.to_string()),
            _ => die(format!(
                "constante {name}: 'value' no es un entero de 64 bits: {}",
                c["value"]
            )),
        };
        let _ = writeln!(out, "/// `{}` — {}:{}", doc_c(s(c, "c")), s(c, "header"), i(c, "line"));
        let _ = writeln!(out, "{}pub const {}: {ty} = {val};", cfg_line(&gate(c)), ident(name));
    }
    (out, consts.len())
}

/// Traduce un árbol de expresión del IR a Rust sobre `u32`. Los parámetros son `u32`.
fn expr(e: &Value, ctx: &str) -> String {
    if let Some(n) = e.get("int") {
        return match (n.as_i64(), n.as_u64()) {
            (_, Some(v)) if v <= u32::MAX as u64 => v.to_string(),
            _ => die(format!("{ctx}: literal fuera de u32: {n}")),
        };
    }
    if let Some(p) = e.get("param") {
        return ident(p.as_str().unwrap_or_else(|| die(format!("{ctx}: param inválido"))));
    }
    let op = s(e, "op");
    if e.get("a").is_some() {
        let a = expr(&e["a"], ctx);
        return match op {
            "~" => format!("(!{a})"),
            "!" => format!("(({a} == 0) as u32)"),
            "+" => a,
            _ => die(format!("{ctx}: operador unario '{op}' no soportado sobre u32")),
        };
    }
    let (l, r) = (expr(&e["l"], ctx), expr(&e["r"], ctx));
    match op {
        "+" | "-" | "*" | "/" | "%" | "<<" | ">>" | "&" | "|" | "^" => format!("({l} {op} {r})"),
        "==" | "!=" | "<" | "<=" | ">" | ">=" => format!("(({l} {op} {r}) as u32)"),
        "&&" => format!("((({l}) != 0 && ({r}) != 0) as u32)"),
        "||" => format!("((({l}) != 0 || ({r}) != 0) as u32)"),
        _ => die(format!("{ctx}: operador '{op}' no soportado")),
    }
}

/// Saca el par de paréntesis que envuelve toda la expresión (rustc avisa `unused_parens`).
fn unparen(e: String) -> String {
    if e.starts_with('(') && e.ends_with(')') {
        let mut depth = 0;
        for (k, ch) in e.char_indices() {
            match ch {
                '(' => depth += 1,
                ')' => depth -= 1,
                _ => {}
            }
            if depth == 0 && k != e.len() - 1 {
                return e;
            }
        }
        return e[1..e.len() - 1].to_string();
    }
    e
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
    let mut out = String::from(GEN_HEADER);
    out.push_str(
        "//! Números de ioctl. La codificación (`_IOC`) sale de las constantes generadas de\n\
                  //! include/uapi/asm-generic/ioctl.h; los tamaños de los argumentos que son tipos\n\
                  //! emitidos se calculan con `size_of`, así que quedan atados al layout verificado.\n\
                  #![allow(non_upper_case_globals, non_snake_case)]\n\n\
                  /// `_IOC(dir, type, nr, size)` del kernel.\n\
                  pub const fn _IOC(dir: u32, ty: u32, nr: u32, size: u32) -> u32 {\n    \
                  (dir << crate::consts::_IOC_DIRSHIFT)\n        \
                  | (ty << crate::consts::_IOC_TYPESHIFT)\n        \
                  | (nr << crate::consts::_IOC_NRSHIFT)\n        \
                  | (size << crate::consts::_IOC_SIZESHIFT)\n}\n\n",
    );
    let ios = ir["ioctls"].as_array().map(Vec::as_slice).unwrap_or(&[]);
    let mut seen = std::collections::BTreeSet::new();
    for io in ios {
        let name = s(io, "name");
        if name == "_IOC" || !seen.insert(name.to_string()) {
            die(format!("ioctl duplicado o con nombre reservado: {name}"));
        }
        let ctx = format!("ioctl {name}");
        let ig = gate(io);
        let cfg = cfg_line(&ig);
        let params: Vec<&str> = io["params"]
            .as_array()
            .map(Vec::as_slice)
            .unwrap_or(&[])
            .iter()
            .filter_map(Value::as_str)
            .collect();
        let (dir, ty, nr) = (
            unparen(expr(&io["dir"], &ctx)),
            unparen(expr(&io["type"], &ctx)),
            unparen(expr(&io["nr"], &ctx)),
        );
        let arg = &io["arg"];
        let mut note = String::new();
        let size = if io["size"].get("int").is_some() && !arg.is_null() {
            let rec = arg["record"].as_str();
            match rec {
                Some(r) if emitted.get(r).is_some_and(|tg| visible(tg, &ig)) => {
                    format!("core::mem::size_of::<crate::types::{}>() as u32", ident(r))
                }
                _ => {
                    let _ = writeln!(
                        note,
                        "/// Argumento: `{}` ({} bytes; el tipo no se emite, el tamaño va como número).",
                        doc_c(s(arg, "c")),
                        i(arg, "size")
                    );
                    expr(&io["size"], &ctx)
                }
            }
        } else {
            unparen(expr(&io["size"], &ctx))
        };
        let _ = writeln!(
            out,
            "/// `{}` — {}:{}",
            doc_c(s(io, "c")),
            s(io, "header"),
            i(io, "line")
        );
        if !arg.is_null() && note.is_empty() {
            let _ = writeln!(out, "/// Argumento: `{}`.", doc_c(s(arg, "c")));
        }
        out.push_str(&note);
        let body = format!("_IOC({dir}, {ty}, {nr}, {size})");
        if params.is_empty() {
            let _ = writeln!(out, "{cfg}pub const {}: u32 = {body};\n", ident(name));
        } else {
            let ps: Vec<String> = params.iter().map(|p| format!("{}: u32", ident(p))).collect();
            let _ = writeln!(
                out,
                "{cfg}pub const fn {}({}) -> u32 {{\n    {body}\n}}\n",
                ident(name),
                ps.join(", ")
            );
        }
    }
    (out, ios.len())
}

fn main() -> ExitCode {
    let args: Vec<String> = env::args().collect();
    if args.len() != 3 && args.len() != 4 {
        eprintln!("uso: midland-uapi-rust UAPI.json DIR_DEL_CRATE [disponibilidad.tsv]");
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
    let mut desde_items = String::new();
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
                .unwrap_or_else(|| die(format!("{t}: versión inválida en: {l}")));
            match c[0] {
                "syscall" => {
                    disp.insert(c[1].to_string(), (c[2].to_string(), c[3].to_string()));
                }
                "item" => {
                    let _ = writeln!(
                        desde_items,
                        "    pub const {}: Version = Version {{ mayor: {ma}, menor: {mi} }};",
                        c[1]
                    );
                }
                x => die(format!("{t}: clase desconocida '{x}'")),
            }
        }
    }
    let mut o = Out {
        disp: disp.clone(),
        disponible: String::new(),
        types: String::new(),
        raw: String::new(),
        owned: String::new(),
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
    let disponible_rs = format!(
        "//! GENERADO por midland-uapi-rust desde UAPI.json y manifest/disponibilidad.tsv. No editar.\n\
         //! El @available de Midland: lo que el kernel tiene que entender y entró después de la v4.0 (lo mínimo que\n\
         //! soporta Midland). Una syscall así se llama con su prueba, que sólo da `sondear` si el kernel la tiene.\n\
         #![allow(clippy::missing_safety_doc)]\n\n#[allow(unused_imports)]\nuse crate::types::*;\n#[allow(unused_imports)]\nuse crate::arch::*;\n\n\
         /// Una versión del kernel de Linux.\n#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]\n\
         pub struct Version {{\n    pub mayor: u16,\n    pub menor: u16,\n}}\n\n\
         const ENOSYS: isize = 38;\n\n{}\n\
         /// Desde qué versión existe cada ioctl, flag o comando que Midland le pasa al kernel. Por ahora es dato: no hay\n\
         /// sondeo genérico para un ioctl (pide su dispositivo).\npub mod desde {{\n    use super::Version;\n{desde_items}}}\n",
        o.disponible
    );
    let (consts_rs, nconsts) = emit_consts(&ir);
    let (ioctl_rs, nioctls) = emit_ioctls(&ir);

    let dir = PathBuf::from(&args[2]);
    let srcd = dir.join("src");
    fs::create_dir_all(&srcd).unwrap_or_else(|e| die(e.to_string()));
    let rev = ir["kernel"]["rev"].as_str().unwrap_or("?");
    let msha = match ir["manifest"]["sha256"].as_str() {
        Some(h) => format!("Some({h:?})"),
        None => "None".to_string(),
    };
    // Las features de un IR juntado: `[features]` en el Cargo.toml y el SHA-256 de cada manifiesto en
    // lib.rs, bajo su cfg. Sin features (el IR de un solo manifiesto) no se agrega nada.
    let features = ir["features"].as_array().map(Vec::as_slice).unwrap_or(&[]);
    let mut feat_lib = String::new();
    let mut feat_toml = String::new();
    for f in features {
        let name = s(f, "name");
        let sha = s(&f["manifest"], "sha256");
        let file = std::path::Path::new(s(&f["manifest"], "path"))
            .file_name()
            .and_then(|n| n.to_str())
            .unwrap_or("?");
        let _ = write!(
            feat_lib,
            "/// SHA-256 del manifiesto de la feature `{name}` ({file}).\n{}pub const MANIFEST_SHA256_{}: &str = {sha:?};\n",
            cfg_line(&[name]),
            name.to_uppercase()
        );
        let _ = writeln!(feat_toml, "{name} = []");
    }
    if !features.is_empty() {
        feat_toml = format!(
            "\n# Una por manifiesto además del base: lo que sólo pide ese manifiesto va bajo su cfg.\n[features]\n{feat_toml}"
        );
    }
    let lib = format!(
        "//! midland-uapi — GENERADO desde UAPI.json (kernel {rev}, {}). No editar.\n\
         //! Sin libc y sin std: habla con el kernel con la instrucción `syscall`.\n\
         #![no_std]\n\n\
         pub mod arch;\npub mod consts;\npub mod disponible;\npub mod fd;\npub mod ioctl;\npub mod owned;\npub mod raw;\npub mod types;\n\n\
         /// Revisión del kernel de la que salen estos tipos y constantes (cimiento del futuro `@available`).\n\
         pub const KERNEL_REV: &str = {rev:?};\n\
         /// SHA-256 del manifiesto que acotó la extracción; `None` si se extrajo sin manifiesto.\n\
         pub const MANIFEST_SHA256: Option<&str> = {msha};\n{feat_lib}\n\
         /// Números de syscall que usa el código escrito a mano (fd.rs).\n\
         pub(crate) mod nr {{\n    pub const CLOSE: usize = {close_nr};\n}}\n",
        s(&ir["kernel"], "arch")
    );
    // La versión de midland-uapi tiene una sola fuente: VERSION, en la raíz del repo (CLAUDE.md, GitLab Flow).
    let version = include_str!(concat!(env!("CARGO_MANIFEST_DIR"), "/../VERSION")).trim();
    let cargo = format!(
        "[package]\nname = \"midland-uapi\"\nversion = \"{version}\"\nedition = \"2024\"\npublish = false\n\n[lib]\npath = \"src/lib.rs\"\n{feat_toml}"
    );
    {
        let (p, c) = ("Cargo.toml", cargo);
        fs::write(dir.join(p), c).unwrap_or_else(|e| die(e.to_string()));
    }
    for (p, c) in [
        ("lib.rs", lib.as_str()),
        ("arch.rs", ARCH_RS),
        ("fd.rs", FD_RS),
        ("consts.rs", &consts_rs),
        ("ioctl.rs", &ioctl_rs),
        ("types.rs", &o.types),
        ("raw.rs", &o.raw),
        ("owned.rs", &o.owned),
        ("disponible.rs", &disponible_rs),
    ] {
        fs::write(srcd.join(p), c).unwrap_or_else(|e| die(e.to_string()));
    }

    let nsys = ir["syscalls"].as_array().map_or(0, Vec::len);
    let ntypes = ir["types"].as_array().map_or(0, Vec::len);
    let coverage = serde_json::json!({
        "kernel": ir["kernel"],
        "syscalls": nsys, "types": ntypes, "opaque_types": o.opaque, "layout_asserts": o.asserts,
        "owned": o.owned_ok, "owned_skipped": o.owned_skip,
        "constants": nconsts, "ioctls": nioctls,
        "skipped_macros": ir["coverage"]["skipped_macros"].as_array().map_or(0, Vec::len),
        "manifest": ir["manifest"],
    });
    let mut coverage = coverage;
    if !features.is_empty() {
        let per: Vec<Value> = features.iter().map(|f| {
            let name = s(f, "name");
            let only = |sec: &str| ir[sec].as_array().map_or(0, |a| a.iter().filter(|x| !gate(x).is_empty() && gate(x).contains(&name)).count());
            serde_json::json!({"name": name, "manifest": f["manifest"], "items": f["items"],
                "gated": {"syscalls": only("syscalls"), "types": only("types"), "constants": only("constants"), "ioctls": only("ioctls")}})
        }).collect();
        coverage["features"] = Value::Array(per);
    }
    fs::write(
        dir.join("COVERAGE.json"),
        serde_json::to_string_pretty(&coverage).unwrap(),
    )
    .unwrap_or_else(|e| die(e.to_string()));
    println!("==> crate en {}", dir.display());
    println!(
        "    tipos: {ntypes} ({} opacos por bitfields) · asserts de layout: {}",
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
