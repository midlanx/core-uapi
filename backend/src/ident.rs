//! Nombres del IR como identificadores de Rust: los que son palabras reservadas van con `r#`.
//! - `id`: el identificador como token (`proc_macro2::Ident`), para el crate que se arma con `quote`.
//! - `ident`: el identificador como texto, para lo de Vulkan (vulkan.rs, vk_oracle.rs), que no se toca.
#![allow(dead_code)]

use proc_macro2::{Ident, Span};

const KEYWORDS: &[&str] = &[
    "as", "break", "const", "continue", "crate", "else", "enum", "extern", "false", "fn", "for", "if", "impl", "in",
    "let", "loop", "match", "mod", "move", "mut", "pub", "ref", "return", "self", "static", "struct", "super", "trait",
    "true", "type", "unsafe", "use", "where", "while", "async", "await", "dyn", "abstract", "become", "box", "do",
    "final", "macro", "override", "priv", "typeof", "unsized", "virtual", "yield", "try", "gen",
];

/// El identificador de Rust para un nombre del IR (`type` → `r#type`). Falla ruidoso si el nombre no es un
/// identificador válido.
pub fn id(s: &str) -> Ident {
    let valid = !s.is_empty()
        && s.chars().next().is_some_and(|c| c == '_' || c.is_ascii_alphabetic())
        && s.chars().all(|c| c == '_' || c.is_ascii_alphanumeric());
    if !valid {
        eprintln!("FALLA: `{s}` no es un identificador de Rust");
        std::process::exit(1);
    }
    if KEYWORDS.contains(&s) {
        Ident::new_raw(s, Span::call_site())
    } else {
        Ident::new(s, Span::call_site())
    }
}

/// El identificador como texto (`type` → `r#type`).
pub fn ident(s: &str) -> String {
    if KEYWORDS.contains(&s) {
        format!("r#{s}")
    } else {
        s.to_string()
    }
}
