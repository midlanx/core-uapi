//! Las piezas de Rust que comparten los emisores: tipos, literales, docs y `cfg` de features, como tokens.

use crate::die;
use crate::ident::id;
use crate::ir::{Field, Ty};
use proc_macro2::{Ident, Literal, TokenStream};
use quote::{format_ident, quote};

pub fn int_ty(size: u64, signed: bool) -> TokenStream {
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
pub fn lit(n: u64) -> Literal {
    Literal::u64_unsuffixed(n)
}

/// `#[doc = " …"]`: una línea de doc (`///`), con el espacio que deja prettyplease después de `///`.
pub fn doc(s: impl AsRef<str>) -> TokenStream {
    let s = format!(" {}", s.as_ref().replace(['\n', '\r'], " "));
    quote!(#[doc = #s])
}

/// `#![doc = " …"]`: una línea de doc del módulo (`//!`).
pub fn doc_mod(s: impl AsRef<str>) -> TokenStream {
    let s = format!(" {}", s.as_ref());
    quote!(#![doc = #s])
}

/// La primera línea de cada archivo generado.
pub fn generated() -> TokenStream {
    doc_mod("GENERADO por midland-uapi-rust desde UAPI.merged.json. No editar.")
}

/// El `#[cfg(...)]` que va antes de cada ítem con gate (las features de Cargo que lo habilitan); nada para la base.
pub fn cfg(gate: &[String]) -> TokenStream {
    match gate {
        [] => quote!(),
        [f] => quote!(#[cfg(feature = #f)]),
        fs => quote!(#[cfg(any(#(feature = #fs),*))]),
    }
}

/// Tipo Rust para un tipo del IR.
pub fn rust_ty(t: &Ty) -> TokenStream {
    match t {
        Ty::Void => quote!(core::ffi::c_void),
        Ty::Int { size, signed } => int_ty(*size, *signed),
        Ty::Float { size: 4 } => quote!(f32),
        Ty::Float { .. } => quote!(f64),
        Ty::Ptr { pointee, is_const, .. } => {
            let inner = rust_ty(pointee);
            if *is_const {
                quote!(*const #inner)
            } else {
                quote!(*mut #inner)
            }
        }
        Ty::Funcptr => quote!(*const core::ffi::c_void),
        Ty::Array { elem, count } => {
            let elem = rust_ty(elem);
            let n = lit((*count).max(0) as u64);
            quote!([#elem; #n])
        }
        Ty::Record { tag } => {
            let tag = id(tag);
            quote!(#tag)
        }
    }
}

/// El nombre de un campo: el del IR, o `_anon<k>` si es anónimo.
pub fn field_id(f: &Field, k: usize) -> Ident {
    match f.name.as_str() {
        "" => format_ident!("_anon{}", k),
        n => id(n),
    }
}
