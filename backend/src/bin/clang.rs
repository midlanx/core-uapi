//! La comparación con clang: arma, desde el IR, dos programas que imprimen `NOMBRE VALOR` para cada constante e
//! ioctl: uno en C (la macro evaluada por clang contra los headers UAPI instalados) y uno en Rust
//! (el crate midland-uapi generado). Si las salidas difieren, el generador o el crate mienten.
//!
//! uso: midland-uapi-clang UAPI.json DIR_SALIDA CRATE [--feature NOMBRE]   (DIR_SALIDA/clang.c, DIR_SALIDA/rust/)
//!
//! CRATE es el midland-uapi generado. Los dos programas corren sobre el kernel solo: el de C con nolibc (la libc
//! mínima del kernel, tools/include/nolibc) y el de Rust con el crate, sin libc.
//!
//! Con un IR juntado (midland-uapi-merge) verifica una vista del crate: sin `--feature`, lo que pide la
//! base, con las features apagadas; con `--feature NOMBRE`, lo que pide el manifiesto de esa feature,
//! con la feature encendida. Un IR de un solo manifiesto es todo base.
#[path = "../ident.rs"]
mod ident;

use ident::ident;
use serde_json::Value;
use std::fmt::Write as _;
use std::{env, fs, process::ExitCode};

/// Los tres juegos de argumentos de las macros con parámetros: ceros, 1,2,3… y 5,17,29…
/// Chicos, para que `nr` entre en 8 bits y `size` en 14.
fn arg_sets(n: usize) -> [Vec<u32>; 3] {
    [
        vec![0; n],
        (1..=n as u32).collect(),
        (0..n as u32).map(|k| 5 + 12 * k).collect(),
    ]
}

/// `include/uapi/linux/x.h` → `linux/x.h`; `arch/x86/include/uapi/asm/x.h` → `asm/x.h`
/// (headers_install deja los de la arquitectura en el mismo árbol).
fn include_of(header: &str) -> Option<&str> {
    header
        .strip_prefix("include/uapi/")
        .or_else(|| header.strip_prefix("arch/x86/include/uapi/"))
}

fn die(msg: impl AsRef<str>) -> ! {
    eprintln!("FALLA: {}", msg.as_ref());
    std::process::exit(1);
}

/// `--comparar C RUST`: corre los dos programas y compara lo que imprimen. 0 si son idénticos.
fn comparar(c: &str, rs: &str) -> ExitCode {
    let correr = |p: &str| {
        let o = std::process::Command::new(p)
            .output()
            .unwrap_or_else(|e| die(format!("{p}: {e}")));
        if !o.status.success() {
            die(format!(
                "{p} salió con {}: {}",
                o.status,
                String::from_utf8_lossy(&o.stderr)
            ));
        }
        String::from_utf8(o.stdout).unwrap_or_else(|e| die(format!("{p}: salida no UTF-8: {e}")))
    };
    let (a, b) = (correr(c), correr(rs));
    let (la, lb): (Vec<&str>, Vec<&str>) = (a.lines().collect(), b.lines().collect());
    let ausentes = la.iter().filter(|l| l.ends_with(" AUSENTE")).count();
    let distintas: Vec<(usize, &str, &str)> = (0..la.len().max(lb.len()))
        .filter_map(|i| {
            let (x, y) = (la.get(i).copied().unwrap_or("-"), lb.get(i).copied().unwrap_or("-"));
            (x != y).then_some((i + 1, x, y))
        })
        .collect();
    if distintas.is_empty() {
        println!(
            "    {} ítems idénticos entre clang y el crate ({ausentes} ausentes en userspace)",
            la.len()
        );
        return ExitCode::SUCCESS;
    }
    for (n, x, y) in distintas.iter().take(40) {
        eprintln!("    línea {n}: clang `{x}` · crate `{y}`");
    }
    eprintln!("FALLA: {} líneas distintas entre clang y el crate", distintas.len());
    ExitCode::FAILURE
}

fn main() -> ExitCode {
    let args: Vec<String> = env::args().collect();
    if args.len() == 4 && args[1] == "--comparar" {
        return comparar(&args[2], &args[3]);
    }
    let view = match &args[1..] {
        [_, _, _] => None,
        [_, _, _, flag, name] if flag == "--feature" => Some(name.as_str()),
        _ => {
            eprintln!("uso: midland-uapi-clang UAPI.json DIR_SALIDA CRATE [--feature NOMBRE]");
            return ExitCode::from(2);
        }
    };
    let ir: Value =
        serde_json::from_str(&fs::read_to_string(&args[1]).unwrap_or_else(|e| die(format!("{}: {e}", args[1]))))
            .unwrap_or_else(|e| die(format!("IR inválido: {e}")));
    if ir["schema"] != "midland-uapi/1" {
        die(format!("schema del IR no soportado: {}", ir["schema"]));
    }
    let empty = vec![];
    if let Some(v) = view
        && !ir["features"]
            .as_array()
            .unwrap_or(&empty)
            .iter()
            .any(|f| f["name"] == v)
    {
        die(format!("el IR no tiene la feature `{v}`"));
    }
    // Los ítems que pide la vista. Un ítem sin `requested_by` (IR de un solo manifiesto) es de la base.
    let wanted = |v: &&Value| match v["requested_by"].as_array() {
        None => view.is_none(),
        Some(r) => r.iter().any(|x| x.as_str() == Some(view.unwrap_or("base"))),
    };
    let consts: Vec<&Value> = ir["constants"]
        .as_array()
        .unwrap_or(&empty)
        .iter()
        .filter(wanted)
        .collect();
    let ios: Vec<&Value> = ir["ioctls"]
        .as_array()
        .unwrap_or(&empty)
        .iter()
        .filter(wanted)
        .collect();
    let name_of = |v: &Value| {
        v["name"]
            .as_str()
            .unwrap_or_else(|| die(format!("IR inválido: {v}")))
            .to_string()
    };

    // Los headers que aparecen en el IR, sin repetir, en orden.
    let mut headers: Vec<&str> = vec![];
    for v in consts.iter().chain(&ios) {
        let h = v["header"].as_str().unwrap_or_else(|| die(format!("IR inválido: {v}")));
        let inc = include_of(h).unwrap_or_else(|| die(format!("header fuera de include/uapi/: {h}")));
        if !headers.contains(&inc) {
            headers.push(inc);
        }
    }

    let mut c = String::from(
        "// GENERADO por midland-uapi-clang. No editar.\n// Cada macro del IR evaluada por clang contra los headers UAPI instalados.\n",
    );
    c.push_str("#include <stdio.h>\n");
    for h in &headers {
        let _ = writeln!(c, "#include <{h}>");
    }
    c.push_str("\nint main(void) {\n");
    let mut r = String::new(); // cuerpo del main de Rust

    for k in &consts {
        let n = name_of(k);
        let (fmt, cast) = if k["unsigned"].as_bool().unwrap_or(false) {
            ("%llu", "unsigned long long")
        } else {
            ("%lld", "long long")
        };
        // Un enumerador (el extractor lo registra con el nombre mismo como texto en C) no es una
        // macro: `#ifdef` no lo ve. Va directo; si no existiera en los headers, C no compila.
        if k["c"].as_str() == Some(n.as_str()) {
            let _ = writeln!(c, "    printf(\"{n} {fmt}\\n\", ({cast})({n}));");
        } else {
            let _ = writeln!(
                c,
                "#ifdef {n}\n    printf(\"{n} {fmt}\\n\", ({cast})({n}));\n#else\n    printf(\"{n} AUSENTE\\n\");\n#endif"
            );
        }
        let _ = writeln!(r, "    p(\"{n}\", midland_uapi::consts::{} as i128);", ident(&n));
    }
    let mut nplain = 0;
    let mut ncalls = 0;
    for io in &ios {
        let n = name_of(io);
        let params = io["params"].as_array().unwrap_or(&empty);
        if params.is_empty() {
            nplain += 1;
            let _ = writeln!(
                c,
                "#ifdef {n}\n    printf(\"{n} %u\\n\", (unsigned)({n}));\n#else\n    printf(\"{n} AUSENTE\\n\");\n#endif"
            );
            let _ = writeln!(r, "    p(\"{n}\", midland_uapi::ioctl::{} as i128);", ident(&n));
        } else {
            for set in arg_sets(params.len()) {
                ncalls += 1;
                let a = set.iter().map(u32::to_string).collect::<Vec<_>>().join(",");
                let _ = writeln!(
                    c,
                    "#ifdef {n}\n    printf(\"{n}({a}) %u\\n\", (unsigned)({n}({a})));\n#else\n    printf(\"{n}({a}) AUSENTE\\n\");\n#endif"
                );
                let _ = writeln!(
                    r,
                    "    p(\"{n}({a})\", midland_uapi::ioctl::{}({a}) as i128);",
                    ident(&n)
                );
            }
        }
    }
    c.push_str("    return 0;\n}\n");

    let rs = format!(
        "//! GENERADO por midland-uapi-clang. No editar.\n\
         //! Imprime las mismas líneas que clang.c, pero desde el crate midland-uapi.\n\
         #![no_std]\n#![allow(unused_unsafe)]\n\n\
         use core::fmt::Write;\n\n\
         struct Out;\n\n\
         impl Write for Out {{\n    fn write_str(&mut self, s: &str) -> core::fmt::Result {{\n        \
         let mut b = s.as_bytes();\n        \
         while !b.is_empty() {{\n            \
         let n = unsafe {{ midland_uapi::raw::write(1, b.as_ptr(), b.len() as u64) }};\n            \
         if n <= 0 {{ return Err(core::fmt::Error); }}\n            \
         b = &b[n as usize..];\n        }}\n        Ok(())\n    }}\n}}\n\n\
         unsafe extern \"C\" {{\n    fn abort() -> !;\n}}\n\n\
         #[panic_handler]\nfn panic(info: &core::panic::PanicInfo) -> ! {{\n    \
         struct Err2;\n    impl Write for Err2 {{\n        fn write_str(&mut self, s: &str) -> core::fmt::Result {{\n            \
         unsafe {{ midland_uapi::raw::write(2, s.as_ptr(), s.len() as u64) }};\n            Ok(())\n        }}\n    }}\n    \
         let _ = writeln!(Err2, \"rust: panic: {{info}}\");\n    unsafe {{ abort() }}\n}}\n\n\
         fn p(name: &str, v: i128) {{\n    let _ = writeln!(Out, \"{{name}} {{v}}\");\n}}\n\n\
         #[unsafe(no_mangle)]\npub extern \"C\" fn main(_argc: i32, _argv: *const *const u8) -> i32 {{\n{r}    0\n}}\n"
    );

    let out = std::path::Path::new(&args[2]);
    let crate_dir = out.join("rust");
    fs::create_dir_all(crate_dir.join("src")).unwrap_or_else(|e| die(format!("{}: {e}", crate_dir.display())));
    let uapi = fs::canonicalize(&args[3])
        .unwrap_or_else(|e| die(format!("{}: {e}", args[3])))
        .display()
        .to_string();
    let write =
        |p: std::path::PathBuf, s: &str| fs::write(&p, s).unwrap_or_else(|e| die(format!("{}: {e}", p.display())));
    write(out.join("clang.c"), &c);
    write(crate_dir.join("src/lib.rs"), &rs);
    write(
        crate_dir.join("Cargo.toml"),
        &format!(
            "[package]\nname = \"comparacion-{}\"\nversion = \"0.0.0\"\nedition = \"2024\"\npublish = false\n\n\
             [workspace]\n\n[lib]\ncrate-type = [\"staticlib\"]\n\n[dependencies]\nmidland-uapi = {{ path = \"{uapi}\"{} }}\n\n\
             [profile.release]\npanic = \"abort\"\n",
            view.unwrap_or("base"),
            view.map(|v| format!(", features = [{v:?}]")).unwrap_or_default()
        ),
    );
    println!(
        "    comparación con clang: {} constantes, {nplain} ioctls sin parámetros, {ncalls} llamadas con parámetros",
        consts.len()
    );
    ExitCode::SUCCESS
}
