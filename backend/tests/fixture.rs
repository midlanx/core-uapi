//! El backend sobre un IR de ejemplo (fixture-v1.json, 5 syscalls, 2 tipos, 19 constantes y 6 ioctls): escribe el
//! crate, el crate compila, y lo que escribió dice lo que el IR pide. No necesita el kernel: es la prueba del CI.
use std::path::PathBuf;
use std::process::Command;

fn generar(nombre: &str) -> PathBuf {
    // Fuera del repo: dentro, cargo lo tomaría como parte del workspace de la raíz.
    let dir = std::env::temp_dir().join(format!("midland-uapi-fixture-{}-{nombre}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    let ir = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("tests/fixture-v1.json");
    let st = Command::new(env!("CARGO_BIN_EXE_midland-uapi-rust"))
        .arg(&ir)
        .arg(&dir)
        .status()
        .unwrap();
    assert!(st.success(), "midland-uapi-rust salió con {st}");
    dir
}

#[test]
fn escribe_el_crate() {
    let dir = generar("crate");
    for f in [
        "Cargo.toml",
        "src/lib.rs",
        "src/raw.rs",
        "src/owned.rs",
        "src/types.rs",
        "src/consts.rs",
        "src/ioctl.rs",
        "src/disponible.rs",
    ] {
        assert!(dir.join(f).is_file(), "falta {f}");
    }
    let raw = std::fs::read_to_string(dir.join("src/raw.rs")).unwrap();
    assert!(raw.contains("pub unsafe fn openat("), "raw.rs sin openat");
    let owned = std::fs::read_to_string(dir.join("src/owned.rs")).unwrap();
    assert!(owned.contains("OwnedFd"), "owned.rs sin OwnedFd: el IR marca fd nuevos");
}

#[test]
fn el_crate_compila() {
    let dir = generar("compila");
    // El crate es no_std y sin dependencias: se verifica para el host (los asserts de layout corren al compilar).
    let st = Command::new(env!("CARGO"))
        .args(["check", "--quiet", "--manifest-path"])
        .arg(dir.join("Cargo.toml"))
        .arg("--target-dir")
        .arg(dir.join("target"))
        .status()
        .unwrap();
    assert!(st.success(), "el crate generado no compila: {st}");
}
