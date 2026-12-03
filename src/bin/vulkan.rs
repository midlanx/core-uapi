//! midland-vk-rust — backend de Vulkan del generador (PoC 12a).
//!
//! Lee VK.json (el IR "midland-vk/1" de midland-vk-extract) y escribe un crate `no_std`:
//! - types.rs: structs/unions `repr(C)` con asserts de layout contra lo que calculó Clang.
//! - typedefs.rs: alias de tipo (handles, VkDeviceSize, enums…).
//! - consts.rs: una `pub const` por enumerador/macro pedido, con el valor que evaluó clang.
//! - pfn.rs: un tipo `PFN_*` por función pedida.
//! - loader.rs: tablas de despacho (global / instancia / dispositivo) que se cargan con la
//!   función de resolución que el llamador pasa (vk_icdGetInstanceProcAddr, etc.).
//!
//! No lee C: lee nuestro IR. Es el mismo esquema que `midland-uapi-rust` (UAPI del kernel).
#[path = "../ident.rs"]
mod ident;

use ident::ident;
use serde_json::Value;
use std::fmt::Write as _;
use std::path::PathBuf;
use std::process::ExitCode;
use std::{env, fs};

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

fn arr<'a>(v: &'a Value, k: &str) -> &'a Vec<Value> {
    v[k].as_array().unwrap_or_else(|| die(format!("IR sin '{k}'")))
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
        _ => die(format!("entero de {size} bytes")),
    }
}

/// Un puntero a función con prototipo en el IR: `unsafe extern "C" fn(..) -> R`.
fn fn_sig(proto: &Value, names: bool) -> String {
    let params: Vec<String> = arr(proto, "params")
        .iter()
        .enumerate()
        .map(|(k, p)| {
            let ty = rust_ty(&p["type"]);
            if names {
                let n = p["name"].as_str().map(ident).unwrap_or_else(|| format!("p{k}"));
                format!("{n}: {ty}")
            } else {
                ty
            }
        })
        .collect();
    let ret = if s(&proto["ret"], "kind") == "void" {
        String::new()
    } else {
        format!(" -> {}", rust_ty(&proto["ret"]))
    };
    format!("unsafe extern \"C\" fn({}){ret}", params.join(", "))
}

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
        // Un puntero a función dentro de un struct es opaco en el IR (types.c): sólo el layout.
        // Los que traen prototipo (parámetros y retornos de PFN) son `Option<fn>`.
        "funcptr" => match t.get("proto") {
            Some(p) => format!("Option<{}>", fn_sig(p, false)),
            None => "*const core::ffi::c_void".into(),
        },
        "array" => {
            let n = i(t, "count");
            if n < 0 {
                die("array flexible en un tipo de Vulkan: no soportado");
            }
            format!("[{}; {n}]", rust_ty(&t["elem"]))
        }
        "record" => ident(s(t, "tag")),
        other => die(format!("tipo del IR no soportado: {other}")),
    }
}

const GEN: &str = "//! GENERADO por midland-vk-rust desde VK.json. No editar.\n";

fn emit_types(ir: &Value) -> (String, usize, usize) {
    let mut o = format!(
        "{GEN}//! Cada tipo lleva asserts de layout contra lo que calculó Clang al leer vulkan_core.h.\n\
                         #![allow(non_camel_case_types, non_snake_case, dead_code)]\n\n"
    );
    let (mut asserts, mut opaque) = (0, 0);
    for t in arr(ir, "types") {
        let tag = ident(s(t, "tag"));
        let (size, align) = (i(t, "size"), i(t, "align"));
        let _ = writeln!(
            o,
            "/// `{} {}` — {}:{}",
            s(t, "kind"),
            s(t, "tag"),
            s(t, "header"),
            i(t, "line")
        );
        if t["incomplete"].as_bool().unwrap_or(false) {
            // Handles de Vulkan (`struct VkImage_T;`): sólo se usan detrás de un puntero.
            opaque += 1;
            let _ = writeln!(o, "#[repr(C)]\npub struct {tag} {{ _opaque: [u8; 0] }}\n");
            continue;
        }
        let fields = arr(t, "fields");
        if fields.iter().any(|f| !f["bit_width"].is_null()) {
            die(format!(
                "{tag}: tiene bitfields (no soportado en el modo Vulkan; hay que pedirlo explícito)"
            ));
        }
        if t["packed"].as_bool().unwrap_or(false) {
            die(format!("{tag}: es packed (no soportado en el modo Vulkan)"));
        }
        let kw = if s(t, "kind") == "union" { "union" } else { "struct" };
        let _ = writeln!(
            o,
            "#[repr(C, align({align}))]\n#[derive(Copy, Clone)]\npub {kw} {tag} {{"
        );
        let fname = |k: usize, f: &Value| {
            let n = s(f, "name");
            if n.is_empty() { format!("_anon{k}") } else { ident(n) }
        };
        for (k, f) in fields.iter().enumerate() {
            let _ = writeln!(o, "    pub {}: {},", fname(k, f), rust_ty(&f["type"]));
        }
        o.push_str("}\n");
        let _ = writeln!(
            o,
            "impl Default for {tag} {{\n    /// Todo en cero, como un inicializador designado de C.\n    fn default() -> Self {{ unsafe {{ core::mem::zeroed() }} }}\n}}"
        );
        for (k, f) in fields.iter().enumerate() {
            let off = i(f, "offset_bits");
            if off % 8 != 0 {
                die(format!("{tag}: offset no alineado a byte"));
            }
            let _ = writeln!(
                o,
                "const _: () = assert!(core::mem::offset_of!({tag}, {}) == {});",
                fname(k, f),
                off / 8
            );
            asserts += 1;
        }
        let _ = writeln!(o, "const _: () = assert!(core::mem::size_of::<{tag}>() == {size});");
        let _ = writeln!(o, "const _: () = assert!(core::mem::align_of::<{tag}>() == {align});\n");
        asserts += 2;
    }
    (o, asserts, opaque)
}

fn emit_typedefs(ir: &Value) -> String {
    let mut o = format!("{GEN}#![allow(non_camel_case_types)]\nuse crate::types::*;\n\n");
    for t in arr(ir, "typedefs") {
        let _ = writeln!(o, "/// `{}`", s(&t["type"], "c"));
        let _ = writeln!(o, "pub type {} = {};", ident(s(t, "name")), rust_ty(&t["type"]));
    }
    o
}

fn emit_consts(ir: &Value) -> String {
    let mut o = format!(
        "{GEN}//! Un enumerador o macro entera por constante, con el valor que evaluó clang. Los enumeradores\n\
                         //! llevan el tipo entero de su enum (u32, o i32 si el enum tiene negativos, como VkResult); las\n\
                         //! macros, el tipo C de su expresión (u32 / u64).\n#![allow(non_upper_case_globals)]\n\n"
    );
    let mut seen = std::collections::BTreeSet::new();
    for c in arr(ir, "constants") {
        let name = s(c, "name");
        if !seen.insert(name) {
            die(format!("constante duplicada: {name}"));
        }
        let unsigned = c["unsigned"].as_bool().unwrap_or(false);
        let size = i(c, "size");
        let enumerator = s(c, "kind") == "enumerator";
        let val = if unsigned {
            c["value"]
                .as_u64()
                .unwrap_or_else(|| die(format!("{name}: valor")))
                .to_string()
        } else {
            i(c, "value").to_string()
        };
        // Una macro `int` con valor no negativo (VK_HEADER_VERSION) se trata como u32.
        let ty = if enumerator || unsigned || i(c, "value") < 0 {
            int_ty(size, !unsigned)
        } else {
            int_ty(size, false)
        };
        let doc = if enumerator {
            format!("enumerador de `{}`", s(c, "enum"))
        } else {
            format!("macro `{}`", s(c, "c").replace(['\n', '\r'], " "))
        };
        let _ = writeln!(o, "/// {doc}\npub const {}: {ty} = {val};", ident(name));
    }
    o
}

fn emit_pfn(ir: &Value) -> String {
    let mut o = format!(
        "{GEN}#![allow(non_camel_case_types, non_snake_case, unused_imports)]\nuse crate::types::*;\nuse crate::typedefs::*;\n\n"
    );
    for p in arr(ir, "pfns") {
        let name = s(p, "name");
        let sig = fn_sig(&p["proto"], true);
        if p["fn"].is_null() {
            // PFN suelto (PFN_vkVoidFunction): puede ser nulo.
            let _ = writeln!(o, "pub type {name} = Option<{sig}>;");
        } else {
            let _ = writeln!(
                o,
                "/// `{}`, nivel {}\npub type {name} = {sig};",
                s(p, "fn"),
                s(p, "level")
            );
        }
    }
    o
}

const LOADER_HEAD: &str = r#"#![allow(non_snake_case, unused_imports)]
//! Cargadores de la tabla de despacho: una `unsafe fn load` por nivel, que resuelve cada función
//! con la función de resolución que le pasa el llamador (en MidlandUI: `vk_icdGetInstanceProcAddr`
//! de radv, sin loader de Vulkan). Falla con el NOMBRE de la primera que no se pudo resolver.
use crate::consts::*;
use crate::pfn::*;
use crate::typedefs::*;

/// `vkGetInstanceProcAddr` / `vk_icdGetInstanceProcAddr`.
pub type PfnGetInstanceProcAddr =
    unsafe extern "C" fn(instance: VkInstance, name: *const core::ffi::c_char) -> PFN_vkVoidFunction;

#[inline(always)]
unsafe fn cast<F>(p: PFN_vkVoidFunction, name: &'static str) -> Result<F, &'static str> {
    const { assert!(core::mem::size_of::<F>() == core::mem::size_of::<PFN_vkVoidFunction>()) };
    match p {
        Some(f) => Ok(unsafe { core::mem::transmute_copy::<unsafe extern "C" fn(), F>(&f) }),
        None => Err(name),
    }
}

"#;

fn emit_loader(ir: &Value) -> (String, [usize; 3]) {
    let pfns = arr(ir, "pfns");
    if !pfns.iter().any(|p| p["name"] == "PFN_vkVoidFunction") {
        die("el loader necesita `vk_pfn PFN_vkVoidFunction` en el manifiesto");
    }
    let mut o = format!("{GEN}{LOADER_HEAD}");
    let mut counts = [0; 3];
    for (lvl, (ty, doc, arg_decl, getter, first)) in [
        (
            "global",
            (
                "VkGlobalFns",
                "Sin instancia: se cargan con `vk_icdGetInstanceProcAddr(NULL, ..)`.",
                "gipa: PfnGetInstanceProcAddr",
                "gipa",
                "core::ptr::null_mut()",
            ),
        ),
        (
            "instance",
            (
                "VkInstanceFns",
                "Con una `VkInstance`.",
                "gipa: PfnGetInstanceProcAddr, instance: VkInstance",
                "gipa",
                "instance",
            ),
        ),
        (
            "device",
            (
                "VkDeviceFns",
                "Con un `VkDevice`, vía `vkGetDeviceProcAddr`.",
                "gdpa: PFN_vkGetDeviceProcAddr, device: VkDevice",
                "gdpa",
                "device",
            ),
        ),
    ] {
        let fns: Vec<&Value> = pfns.iter().filter(|p| p["level"] == lvl).collect();
        if fns.is_empty() {
            continue;
        }
        let idx = ["global", "instance", "device"].iter().position(|x| *x == lvl).unwrap();
        counts[idx] = fns.len();
        if lvl == "device" && !pfns.iter().any(|p| p["fn"] == "vkGetDeviceProcAddr") {
            die("hay funciones de dispositivo y falta `vk_instance_fn vkGetDeviceProcAddr`");
        }
        let _ = writeln!(o, "/// {doc}\n#[derive(Copy, Clone)]\npub struct {ty} {{");
        for p in &fns {
            let _ = writeln!(o, "    pub {}: {},", s(p, "fn"), s(p, "name"));
        }
        o.push_str("}\n\n");
        let _ = writeln!(
            o,
            "impl {ty} {{\n    /// # Safety\n    /// `{getter}` tiene que ser la función de resolución de un driver de Vulkan vivo.\n    pub unsafe fn load({arg_decl}) -> Result<Self, &'static str> {{\n        Ok(Self {{"
        );
        for p in &fns {
            let n = s(p, "fn");
            let _ = writeln!(
                o,
                "            {n}: unsafe {{ cast({getter}({first}, c\"{n}\".as_ptr()), \"{n}\")? }},"
            );
        }
        o.push_str("        })\n    }\n}\n\n");
    }
    (o, counts)
}

fn main() -> ExitCode {
    let args: Vec<String> = env::args().collect();
    if args.len() != 3 {
        eprintln!("uso: midland-vk-rust VK.json DIR_DEL_CRATE");
        return ExitCode::from(2);
    }
    let ir: Value =
        serde_json::from_str(&fs::read_to_string(&args[1]).unwrap_or_else(|e| die(format!("{}: {e}", args[1]))))
            .unwrap_or_else(|e| die(format!("IR inválido: {e}")));
    if ir["schema"] != "midland-vk/1" {
        die(format!("schema del IR no soportado: {}", ir["schema"]));
    }
    let (types_rs, asserts, opaque) = emit_types(&ir);
    let typedefs_rs = emit_typedefs(&ir);
    let consts_rs = emit_consts(&ir);
    let pfn_rs = emit_pfn(&ir);
    let (loader_rs, counts) = emit_loader(&ir);

    let msha = s(&ir["manifest"], "sha256");
    let lib = format!(
        "//! midland-vk — GENERADO desde VK.json ({}, manifiesto {msha}). No editar.\n\
         //! Bindings de Vulkan acotados por manifiesto. Sin libc y sin std: sólo tipos y punteros a función.\n\
         #![no_std]\n\n\
         pub mod consts;\npub mod loader;\npub mod pfn;\npub mod types;\npub mod typedefs;\n\n\
         pub use consts::*;\npub use loader::*;\npub use pfn::*;\npub use types::*;\npub use typedefs::*;\n\n\
         /// SHA-256 del manifiesto que acotó la extracción.\npub const MANIFEST_SHA256: &str = {msha:?};\n",
        s(&ir, "header")
    );
    let cargo = "[package]\nname = \"midland-vk\"\nversion = \"0.0.0\"\nedition = \"2024\"\npublish = false\n\n[lib]\npath = \"src/lib.rs\"\n";

    let dir = PathBuf::from(&args[2]);
    let srcd = dir.join("src");
    fs::create_dir_all(&srcd).unwrap_or_else(|e| die(e.to_string()));
    let w = |p: PathBuf, c: &str| fs::write(&p, c).unwrap_or_else(|e| die(format!("{}: {e}", p.display())));
    w(dir.join("Cargo.toml"), cargo);
    for (p, c) in [
        ("lib.rs", &lib),
        ("types.rs", &types_rs),
        ("typedefs.rs", &typedefs_rs),
        ("consts.rs", &consts_rs),
        ("pfn.rs", &pfn_rs),
        ("loader.rs", &loader_rs),
    ] {
        w(srcd.join(p), c);
    }
    let ntypes = arr(&ir, "types").len();
    let nroots = arr(&ir, "roots").len();
    let coverage = serde_json::json!({
        "header": ir["header"], "manifest": ir["manifest"], "roots": nroots, "types": ntypes, "opaque_handles": opaque,
        "layout_asserts": asserts, "typedefs": arr(&ir, "typedefs").len(), "constants": arr(&ir, "constants").len(),
        "pfns": arr(&ir, "pfns").len(), "functions": { "global": counts[0], "instance": counts[1], "device": counts[2] },
    });
    w(
        dir.join("COVERAGE.json"),
        &serde_json::to_string_pretty(&coverage).unwrap(),
    );
    println!("==> crate en {}", dir.display());
    println!(
        "    tipos: {ntypes} ({nroots} raíz, {} alcanzados, {opaque} handles opacos) · asserts de layout: {asserts}",
        ntypes - nroots
    );
    println!(
        "    typedefs: {} · constantes: {} · PFN: {} (global {}, instancia {}, dispositivo {})",
        arr(&ir, "typedefs").len(),
        arr(&ir, "constants").len(),
        arr(&ir, "pfns").len(),
        counts[0],
        counts[1],
        counts[2]
    );
    ExitCode::SUCCESS
}
