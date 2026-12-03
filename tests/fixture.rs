//! El generador sobre un IR de ejemplo (fixture-v1.json: 7 syscalls, 2 tipos, 20 constantes, 6 ioctls, las 3 features
//! y la disponibilidad): rellena una copia del crate (midland-uapi/ sin src/gen/), el crate compila, y lo que escribió
//! dice lo que el IR pide. También, que falle ruidoso cuando el IR y el crate no encajan. No necesita el kernel.
use serde_json::Value;
use std::path::{Path, PathBuf};
use std::process::{Command, Output};

fn repo() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR"))
}

/// Una copia de lo escrito a mano del crate (Cargo.toml y src/*.rs), en un directorio temporal propio.
fn crate_copy(nombre: &str) -> PathBuf {
    let dir = std::env::temp_dir().join(format!("midland-uapi-fixture-{}-{nombre}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(dir.join("src")).unwrap();
    let orig = repo().join("midland-uapi");
    std::fs::copy(orig.join("Cargo.toml"), dir.join("Cargo.toml")).unwrap();
    for e in std::fs::read_dir(orig.join("src")).unwrap() {
        let p = e.unwrap().path();
        if p.is_file() {
            std::fs::copy(&p, dir.join("src").join(p.file_name().unwrap())).unwrap();
        }
    }
    dir
}

fn fixture() -> Value {
    serde_json::from_str(&std::fs::read_to_string(repo().join("tests/fixture-v1.json")).unwrap()).unwrap()
}

/// Corre el generador con `ir` sobre una copia del crate.
fn generar(nombre: &str, ir: &Value) -> (PathBuf, Output) {
    let dir = crate_copy(nombre);
    let ir_path = dir.join("ir.json");
    std::fs::write(&ir_path, serde_json::to_string(ir).unwrap()).unwrap();
    let out = Command::new(env!("CARGO_BIN_EXE_midland-uapi-rust"))
        .arg(&ir_path)
        .arg(&dir)
        .output()
        .unwrap();
    (dir, out)
}

fn generar_ok(nombre: &str) -> PathBuf {
    let (dir, out) = generar(nombre, &fixture());
    assert!(
        out.status.success(),
        "midland-uapi-rust salió con {}: {}",
        out.status,
        String::from_utf8_lossy(&out.stderr)
    );
    dir
}

/// El generador tiene que fallar, y decir cada uno de `por_que` en stderr.
fn falla(nombre: &str, ir: &Value, por_que: &[&str]) {
    let (_, out) = generar(nombre, ir);
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(!out.status.success(), "tenía que fallar y salió bien");
    for p in por_que {
        assert!(err.contains(p), "el error no dice `{p}`: {err}");
    }
}

fn leer(dir: &Path, f: &str) -> String {
    std::fs::read_to_string(dir.join(f)).unwrap_or_else(|e| panic!("{f}: {e}"))
}

#[test]
fn escribe_src_gen() {
    let dir = generar_ok("gen");
    for f in [
        "types.rs",
        "raw.rs",
        "owned.rs",
        "consts.rs",
        "ioctl.rs",
        "disponible.rs",
        "meta.rs",
        "COVERAGE.json",
    ] {
        assert!(dir.join("src/gen").join(f).is_file(), "falta src/gen/{f}");
    }
    // Lo escrito a mano no lo toca el generador.
    assert_eq!(leer(&dir, "src/lib.rs"), leer(&repo(), "midland-uapi/src/lib.rs"));
    assert_eq!(leer(&dir, "Cargo.toml"), leer(&repo(), "midland-uapi/Cargo.toml"));
    let raw = leer(&dir, "src/gen/raw.rs");
    assert!(raw.contains("pub unsafe fn openat("), "raw.rs sin openat");
    let owned = leer(&dir, "src/gen/owned.rs");
    assert!(owned.contains("OwnedFd"), "owned.rs sin OwnedFd: el IR marca fd nuevos");
}

#[test]
fn disponible_sale_del_ir() {
    let dir = generar_ok("disponible");
    let disp = leer(&dir, "src/gen/disponible.rs");
    // membarrier: `desde` y `sondeo` → prueba, y raw::membarrier deprecada.
    assert!(
        disp.contains("pub struct Membarrier(());"),
        "sin la prueba de membarrier"
    );
    assert!(disp.contains("pub const PISO: Version"), "sin el piso");
    let raw = leer(&dir, "src/gen/raw.rs");
    assert_eq!(raw.matches("#[deprecated").count(), 1, "sólo membarrier va deprecada");
    // mlock2: `desde` sin `sondeo` → sin prueba (no se inventa), su versión en disponible::desde, bajo su feature.
    assert!(
        !disp.contains("pub struct Mlock2"),
        "mlock2 no tiene sondeo: no lleva prueba"
    );
    assert!(
        disp.contains("pub const mlock2: Version"),
        "mlock2 sin su versión en desde"
    );
    // Una constante con `desde` y `gate`: su versión bajo su cfg.
    assert!(
        disp.contains("#[cfg(feature = \"audio\")]\n    pub const MEMBARRIER_CMD_GLOBAL: Version"),
        "MEMBARRIER_CMD_GLOBAL sin su versión bajo cfg: {disp}"
    );
}

#[test]
fn el_crate_compila() {
    let dir = generar_ok("compila");
    // El crate es no_std y sin dependencias: se verifica para el host (los asserts de layout corren al compilar), sin
    // features y con todas.
    for features in [None, Some("--all-features")] {
        let st = Command::new(env!("CARGO"))
            .args(["check", "--quiet", "--manifest-path"])
            .arg(dir.join("Cargo.toml"))
            .arg("--target-dir")
            .arg(dir.join("target"))
            .args(features)
            .status()
            .unwrap();
        assert!(st.success(), "el crate generado no compila ({features:?}): {st}");
    }
}

#[test]
fn una_feature_del_ir_que_el_crate_no_declara_falla() {
    let mut ir = fixture();
    let mut extra = ir["features"][0].clone();
    extra["name"] = "video".into();
    ir["features"].as_array_mut().unwrap().push(extra);
    falla("feature-de-mas", &ir, &["\"video\"", "no declara"]);
}

#[test]
fn una_feature_del_crate_que_el_ir_no_trae_falla() {
    let mut ir = fixture();
    ir["features"]
        .as_array_mut()
        .unwrap()
        .retain(|f| f["name"] != "wayland");
    falla("feature-de-menos", &ir, &["\"wayland\"", "el IR no trae"]);
}

#[test]
fn un_campo_que_falta_falla_con_su_ruta() {
    let mut ir = fixture();
    ir["syscalls"][1].as_object_mut().unwrap().remove("nr");
    falla("sin-nr", &ir, &["syscalls[1]", "nr"]);
}

#[test]
fn un_ir_sin_disponibilidad_falla() {
    let mut ir = fixture();
    ir.as_object_mut().unwrap().remove("disponibilidad");
    falla("sin-disponibilidad", &ir, &["disponibilidad"]);
}
