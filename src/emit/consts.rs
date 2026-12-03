//! consts.rs: una `pub const` por `#define` entero de los headers de los manifiestos.

use crate::die;
use crate::ident::id;
use crate::ir::Ir;
use crate::render;
use crate::tokens::{cfg, doc, doc_mod, generated};
use proc_macro2::Literal;
use quote::quote;
use std::collections::BTreeSet;

pub fn emit(ir: &Ir) -> String {
    let mut seen = BTreeSet::new();
    let mut items = Vec::new();
    for c in &ir.constants {
        let name = &c.name;
        if !seen.insert(name.as_str()) {
            die(format!("constante duplicada en el IR: {name}"));
        }
        // El tipo es el menor de u32/i32/u64/i64 que representa el valor.
        let (ty, val) = match (c.value.as_i64(), c.value.as_u64()) {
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
                c.value
            )),
        };
        let d = doc(format!("`{}` — {}:{}", c.c, c.header, c.line));
        let cfg = cfg(&c.gate);
        let n = id(name);
        items.push(quote! {
            #d
            #cfg
            pub const #n: #ty = #val;
        });
    }
    let h1 = generated();
    let h2 =
        doc_mod("Un `#define` entero de los headers de los manifiestos por constante, con el valor que calculó clang.");
    let h3 = doc_mod("El tipo es el menor de u32/i32/u64/i64 que lo representa.");
    render::file(
        "consts.rs",
        quote! {
            #h1
            #h2
            #h3
            #![allow(non_upper_case_globals, non_snake_case)]
            #(#items)*
        },
    )
}
