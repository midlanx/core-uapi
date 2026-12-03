//! Validar y escribir: cada archivo generado se valida como un archivo de Rust (`syn`) y se escribe formateado
//! (`prettyplease`). El generador no escribe Rust como texto.

use crate::die;
use proc_macro2::TokenStream;
use std::fs;
use std::path::Path;

/// Valida el archivo como Rust y lo devuelve formateado. Si el Rust generado no es válido, falla ruidoso con el
/// archivo y el error de syn.
pub fn file(what: &str, tokens: TokenStream) -> String {
    let file: syn::File =
        syn::parse2(tokens).unwrap_or_else(|e| die(format!("{what}: el Rust generado no es válido: {e}")));
    prettyplease::unparse(&file)
}

/// Escribe `src/gen/` del crate desde cero: lo que había se borra, así no queda un archivo que el IR ya no pide.
pub fn write_gen(crate_dir: &Path, files: &[(&str, String)]) {
    let gen_dir = crate_dir.join("src/gen");
    if gen_dir.exists() {
        fs::remove_dir_all(&gen_dir).unwrap_or_else(|e| die(format!("{}: {e}", gen_dir.display())));
    }
    fs::create_dir_all(&gen_dir).unwrap_or_else(|e| die(format!("{}: {e}", gen_dir.display())));
    for (name, content) in files {
        let p = gen_dir.join(name);
        fs::write(&p, content).unwrap_or_else(|e| die(format!("{}: {e}", p.display())));
    }
}
