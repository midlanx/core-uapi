//! Oráculo del modo Vulkan: arma, desde el IR, dos programas que imprimen las mismas líneas: uno en
//! C (clang compilando vulkan_core.h: `sizeof`, `_Alignof`, `offsetof`, el valor de cada constante) y
//! uno en Rust (el crate generado, o un crate escrito a mano que se incluye por ruta). Si las salidas
//! difieren, el generador o el crate mienten. Además el C declara, por cada PFN, un `_Static_assert`
//! de compatibilidad de tipos entre el typedef del header y el prototipo armado con las cadenas C del
//! IR: si el extractor se equivocó en un parámetro, el programa C no compila.
//!
//! uso: midland-vk-oracle VK.json DIR_SALIDA [--rust-file RUTA.rs | --crate RUTA] [--only-types ARCHIVO] [--ash]
//!   --crate RUTA       el crate generado (por defecto: DIR_SALIDA/../midland-vk), dependencia `midland-vk`
//!   --rust-file RUTA   un solo .rs escrito a mano que se incluye como `mod vk` (sin dependencias)
//!   --only-types ARCH  una lista de tags (uno por línea); los tipos que no están se saltean y se cuentan
//!   --ash              compara con el crate `ash` (nombres sin `Vk`, campos en snake_case): sólo tipos
//!   --ash-path RUTA    ruta de ash en el Cargo.toml del oráculo (default: la del registro, versión fijada)
#[path = "../ident.rs"]
mod ident;

use ident::ident;
use serde_json::Value;
use std::fmt::Write as _;
use std::{env, fs, process::ExitCode};

fn die(msg: impl AsRef<str>) -> ! {
    eprintln!("FALLA: {}", msg.as_ref());
    std::process::exit(1);
}

fn s<'a>(v: &'a Value, k: &str) -> &'a str {
    v[k].as_str()
        .unwrap_or_else(|| die(format!("IR inválido: falta '{k}' en {v}")))
}

fn arr<'a>(v: &'a Value, k: &str) -> &'a Vec<Value> {
    v[k].as_array().unwrap_or_else(|| die(format!("IR sin '{k}'")))
}

/// `pNext` → `p_next`, `sType` → `s_type`, `deviceID` → `device_id`, `maxImageDimension1D` →
/// `max_image_dimension1_d` (la regla de ash para los campos de Vulkan): un guion bajo antes de una
/// mayúscula si la anterior es minúscula o dígito, o si es el final de una sigla (mayúscula que
/// precede a una minúscula).
fn snake(n: &str) -> String {
    let c: Vec<char> = n.chars().collect();
    let mut o = String::new();
    for (k, &ch) in c.iter().enumerate() {
        if ch.is_ascii_uppercase() && k > 0 {
            let prev = c[k - 1];
            let next_lower = c.get(k + 1).is_some_and(|x| x.is_ascii_lowercase());
            if prev.is_ascii_lowercase() || prev.is_ascii_digit() || (prev.is_ascii_uppercase() && next_lower) {
                o.push('_');
            }
        }
        o.push(ch.to_ascii_lowercase());
    }
    o
}

fn main() -> ExitCode {
    let args: Vec<String> = env::args().collect();
    if args.len() < 3 {
        eprintln!(
            "uso: midland-vk-oracle VK.json DIR_SALIDA [--rust-file RUTA.rs | --crate RUTA] [--only-types ARCHIVO] [--ash]"
        );
        return ExitCode::from(2);
    }
    let ir: Value =
        serde_json::from_str(&fs::read_to_string(&args[1]).unwrap_or_else(|e| die(format!("{}: {e}", args[1]))))
            .unwrap_or_else(|e| die(format!("IR inválido: {e}")));
    if ir["schema"] != "midland-vk/1" {
        die(format!("schema del IR no soportado: {}", ir["schema"]));
    }
    let out = std::path::Path::new(&args[2]);
    let (mut rust_file, mut crate_path, mut only, mut ash, mut ash_path) = (None, None, None, false, None);
    let mut k = 3;
    while k < args.len() {
        match args[k].as_str() {
            "--rust-file" => {
                rust_file = args.get(k + 1).cloned();
                k += 1;
            }
            "--crate" => {
                crate_path = args.get(k + 1).cloned();
                k += 1;
            }
            "--only-types" => {
                only = args.get(k + 1).cloned();
                k += 1;
            }
            "--ash-path" => {
                ash_path = args.get(k + 1).cloned();
                k += 1;
            }
            "--ash" => ash = true,
            other => die(format!("opción desconocida {other}")),
        }
        k += 1;
    }
    let only: Option<Vec<String>> = only.map(|p| {
        fs::read_to_string(&p)
            .unwrap_or_else(|e| die(format!("{p}: {e}")))
            .lines()
            .map(|l| l.trim().to_string())
            .filter(|l| !l.is_empty())
            .collect()
    });

    // Prefijo de los tipos en el programa Rust.
    let pre = if ash {
        "ash::vk::"
    } else if rust_file.is_some() {
        "vk::"
    } else {
        "midland_vk::"
    };
    let tyname = |tag: &str| {
        if ash {
            tag.strip_prefix("Vk").unwrap_or(tag).to_string()
        } else {
            ident(tag)
        }
    };

    let mut c = String::from(
        "// GENERADO por midland-vk-oracle. No editar.\n// Layouts y constantes según clang sobre vulkan_core.h.\n\
                              #include <stddef.h>\n#include <stdio.h>\n#include <vulkan/vulkan_core.h>\n\nint main(void) {\n",
    );
    let mut r = String::new();
    let (mut nconst, mut ntype, mut nfield, mut ntd, mut npfn, mut nskip) = (0, 0, 0, 0, 0, 0);

    if !ash {
        for k in arr(&ir, "constants") {
            let n = s(k, "name");
            let (fmt, cast) = if k["unsigned"].as_bool().unwrap_or(false) {
                ("%llu", "unsigned long long")
            } else {
                ("%lld", "long long")
            };
            let _ = writeln!(c, "    printf(\"const {n} {fmt}\\n\", ({cast})({n}));");
            let _ = writeln!(r, "    p(\"const {n}\", {pre}{} as i128);", ident(n));
            nconst += 1;
        }
    }
    for t in arr(&ir, "types") {
        if t["incomplete"].as_bool().unwrap_or(false) {
            continue;
        }
        let tag = s(t, "tag");
        if let Some(only) = &only
            && !only.iter().any(|o| o == tag)
        {
            nskip += 1;
            continue;
        }
        let kw = s(t, "kind");
        let rt = format!("{pre}{}", tyname(tag));
        let _ = writeln!(
            c,
            "    printf(\"sizeof {tag} %zu\\n\", sizeof({kw} {tag}));\n    printf(\"alignof {tag} %zu\\n\", _Alignof({kw} {tag}));"
        );
        let _ = writeln!(
            r,
            "    p(\"sizeof {tag}\", core::mem::size_of::<{rt}>() as i128);\n    p(\"alignof {tag}\", core::mem::align_of::<{rt}>() as i128);"
        );
        ntype += 1;
        for f in arr(t, "fields") {
            let name = s(f, "name");
            if name.is_empty() {
                die(format!("{tag}: campo anónimo (el oráculo no lo cubre)"));
            }
            let rname = if ash { snake(name) } else { ident(name) };
            let _ = writeln!(
                c,
                "    printf(\"offsetof {tag}.{name} %zu\\n\", offsetof({kw} {tag}, {name}));"
            );
            let _ = writeln!(
                r,
                "    p(\"offsetof {tag}.{name}\", core::mem::offset_of!({rt}, {rname}) as i128);"
            );
            nfield += 1;
        }
    }
    if !ash {
        for t in arr(&ir, "typedefs") {
            let n = s(t, "name");
            let _ = writeln!(c, "    printf(\"sizeof typedef {n} %zu\\n\", sizeof({n}));");
            let _ = writeln!(
                r,
                "    p(\"sizeof typedef {n}\", core::mem::size_of::<{pre}{}>() as i128);",
                ident(n)
            );
            ntd += 1;
        }
        for p in arr(&ir, "pfns") {
            let n = s(p, "name");
            let proto = &p["proto"];
            if !p["fn"].is_null() {
                let ps: Vec<&str> = arr(proto, "params").iter().map(|a| s(&a["type"], "c")).collect();
                let ps = if ps.is_empty() {
                    "void".to_string()
                } else {
                    ps.join(", ")
                };
                // Un retorno que es puntero a función no se puede escribir inline en C: se usa el typedef.
                let ret = match (s(&proto["ret"], "kind"), s(&proto["ret"], "c")) {
                    ("funcptr", "void (*)(void)") => "PFN_vkVoidFunction",
                    ("funcptr", other) => die(format!(
                        "{n}: retorno puntero a función `{other}` que el oráculo no sabe escribir"
                    )),
                    (_, c) => c,
                };
                let _ = writeln!(
                    c,
                    "    _Static_assert(__builtin_types_compatible_p({n}, {ret} (*)({ps})), \"{n}: el IR no coincide con el header\");"
                );
            }
            let _ = writeln!(c, "    printf(\"sizeof pfn {n} %zu\\n\", sizeof({n}));");
            let _ = writeln!(
                r,
                "    p(\"sizeof pfn {n}\", core::mem::size_of::<{pre}{n}>() as i128);"
            );
            npfn += 1;
        }
    }
    c.push_str("    return 0;\n}\n");

    // ash pide `alloc`: el oráculo nunca aloca, así que el allocator es uno que falla (no se usa).
    let hdr = if ash {
        "#![allow(deprecated)]\nextern crate alloc;\n\n\
         struct NoAlloc;\n\
         unsafe impl core::alloc::GlobalAlloc for NoAlloc {\n    \
         unsafe fn alloc(&self, _: core::alloc::Layout) -> *mut u8 { core::ptr::null_mut() }\n    \
         unsafe fn dealloc(&self, _: *mut u8, _: core::alloc::Layout) {}\n}\n\
         #[global_allocator]\nstatic A: NoAlloc = NoAlloc;\n"
    } else {
        "#![allow(unused_unsafe)]\n"
    };
    let modline = match &rust_file {
        Some(f) => format!(
            "#[path = {:?}]\nmod vk;\n\n",
            fs::canonicalize(f)
                .unwrap_or_else(|e| die(format!("{f}: {e}")))
                .display()
                .to_string()
        ),
        None => String::new(),
    };
    let rs = format!(
        "//! GENERADO por midland-vk-oracle. No editar. Imprime las mismas líneas que oracle.c.\n\
         #![no_std]\n{hdr}\n{modline}use core::fmt::Write;\n\n\
         struct Out;\n\n\
         unsafe extern \"C\" {{\n    fn write(fd: i32, buf: *const u8, n: usize) -> isize;\n    fn abort() -> !;\n}}\n\n\
         impl Write for Out {{\n    fn write_str(&mut self, s: &str) -> core::fmt::Result {{\n        \
         let mut b = s.as_bytes();\n        while !b.is_empty() {{\n            \
         let n = unsafe {{ write(1, b.as_ptr(), b.len()) }};\n            \
         if n <= 0 {{ return Err(core::fmt::Error); }}\n            b = &b[n as usize..];\n        }}\n        Ok(())\n    }}\n}}\n\n\
         #[panic_handler]\nfn panic(_: &core::panic::PanicInfo) -> ! {{ unsafe {{ abort() }} }}\n\n\
         fn p(name: &str, v: i128) {{\n    let _ = writeln!(Out, \"{{name}} {{v}}\");\n}}\n\n\
         #[unsafe(no_mangle)]\npub extern \"C\" fn main(_argc: i32, _argv: *const *const u8) -> i32 {{\n{r}    0\n}}\n"
    );

    let crate_dir = out.join("oracle-rs");
    fs::create_dir_all(crate_dir.join("src")).unwrap_or_else(|e| die(format!("{}: {e}", crate_dir.display())));
    let dep = if ash {
        let p = ash_path.unwrap_or_else(|| "=0.38.0+1.3.281".to_string());
        if p.starts_with('=') {
            format!("ash = {{ version = {:?}, default-features = false }}\n", p)
        } else {
            format!("ash = {{ path = {:?}, default-features = false }}\n", p)
        }
    } else if rust_file.is_some() {
        String::new()
    } else {
        let p = crate_path.unwrap_or_else(|| {
            let abs = fs::canonicalize(out).unwrap_or_else(|e| die(format!("{}: {e}", out.display())));
            abs.parent().unwrap_or(&abs).join("midland-vk").display().to_string()
        });
        format!("midland-vk = {{ path = {p:?} }}\n")
    };
    let write =
        |p: std::path::PathBuf, s: &str| fs::write(&p, s).unwrap_or_else(|e| die(format!("{}: {e}", p.display())));
    write(out.join("oracle.c"), &c);
    write(crate_dir.join("src/lib.rs"), &rs);
    write(
        crate_dir.join("Cargo.toml"),
        &format!(
            "[package]\nname = \"vk-oracle-rs\"\nversion = \"0.0.0\"\nedition = \"2024\"\npublish = false\n\n\
         [workspace]\n\n[lib]\ncrate-type = [\"staticlib\"]\n\n[dependencies]\n{dep}\n[profile.release]\npanic = \"abort\"\n"
        ),
    );
    println!(
        "    oráculo: {nconst} constantes · {ntype} tipos con layout ({nfield} offsets) · {ntd} typedefs · {npfn} PFN · {nskip} tipos salteados (no están en el crate comparado)"
    );
    println!("    ítems (líneas): {}", nconst + ntype * 2 + nfield + ntd + npfn);
    ExitCode::SUCCESS
}
