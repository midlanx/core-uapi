//! ioctl.rs: `_IOC` y una const (o `const fn`, si la macro lleva parámetros) por ioctl.

use crate::die;
use crate::features::visible;
use crate::ident::id;
use crate::ir::{Expr, Ir};
use crate::render;
use crate::tokens::{cfg, doc, doc_mod, generated};
use proc_macro2::{Delimiter, Literal, TokenStream, TokenTree};
use quote::quote;
use std::collections::{BTreeMap, BTreeSet};

/// Traduce un árbol de expresión del IR a Rust sobre `u32`. Los parámetros son `u32`.
fn expr(e: &Expr, ctx: &str) -> TokenStream {
    match e {
        Expr::Int { int } => match int.as_u64() {
            Some(v) if v <= u32::MAX as u64 => {
                let l = Literal::u32_unsuffixed(v as u32);
                quote!(#l)
            }
            _ => die(format!("{ctx}: literal fuera de u32: {int}")),
        },
        Expr::Param { param } => {
            let p = id(param);
            quote!(#p)
        }
        Expr::Unary { op, a } => {
            let a = expr(a, ctx);
            match op.as_str() {
                "~" => quote!((!#a)),
                "!" => quote!(((#a == 0) as u32)),
                "+" => a,
                _ => die(format!("{ctx}: operador unario '{op}' no soportado sobre u32")),
            }
        }
        Expr::Binary { op, l, r } => {
            let (l, r) = (expr(l, ctx), expr(r, ctx));
            let opt: TokenStream = match op.as_str() {
                "+" | "-" | "*" | "/" | "%" | "<<" | ">>" | "&" | "|" | "^" | "==" | "!=" | "<" | "<=" | ">" | ">=" => {
                    op.parse()
                        .unwrap_or_else(|e| die(format!("{ctx}: operador '{op}': {e}")))
                }
                "&&" => return quote!((((#l) != 0 && (#r) != 0) as u32)),
                "||" => return quote!((((#l) != 0 || (#r) != 0) as u32)),
                _ => die(format!("{ctx}: operador '{op}' no soportado")),
            };
            match op.as_str() {
                "==" | "!=" | "<" | "<=" | ">" | ">=" => quote!(((#l #opt #r) as u32)),
                _ => quote!((#l #opt #r)),
            }
        }
    }
}

/// Saca el par de paréntesis que envuelve toda la expresión (rustc avisa `unused_parens`).
fn unparen(e: TokenStream) -> TokenStream {
    let mut it = e.clone().into_iter();
    match (it.next(), it.next()) {
        (Some(TokenTree::Group(g)), None) if g.delimiter() == Delimiter::Parenthesis => g.stream(),
        _ => e,
    }
}

pub fn emit(ir: &Ir) -> String {
    for need in ["_IOC_NRSHIFT", "_IOC_TYPESHIFT", "_IOC_SIZESHIFT", "_IOC_DIRSHIFT"] {
        // `_IOC` va sin cfg: sus constantes tienen que ser de la base.
        if !ir.constants.iter().any(|c| c.name == need && c.gate.is_empty()) {
            die(format!(
                "falta la constante {need}: el manifiesto tiene que pedir `header include/uapi/asm-generic/ioctl.h`"
            ));
        }
    }
    // Los tipos emitidos, con sus features: un ioctl usa `size_of` sólo si el tipo existe cada vez que existe el ioctl
    // (ver `visible`); si no, el tamaño va como número, igual que sin el tipo.
    let emitted: BTreeMap<&str, &[String]> = ir.types.iter().map(|t| (t.tag.as_str(), t.gate.as_slice())).collect();
    let mut seen = BTreeSet::new();
    let mut items = Vec::new();
    for io in &ir.ioctls {
        let name = &io.name;
        if name == "_IOC" || !seen.insert(name.as_str()) {
            die(format!("ioctl duplicado o con nombre reservado: {name}"));
        }
        let ctx = format!("ioctl {name}");
        let cfg = cfg(&io.gate);
        let params: Vec<_> = io.params.iter().map(|p| id(p)).collect();
        let (dir, ty, nr) = (
            unparen(expr(&io.dir, &ctx)),
            unparen(expr(&io.ty, &ctx)),
            unparen(expr(&io.nr, &ctx)),
        );
        let mut docs = vec![doc(format!("`{}` — {}:{}", io.c, io.header, io.line))];
        let size = match (&io.size, &io.arg) {
            (Expr::Int { .. }, Some(arg)) => match &arg.record {
                Some(r) if emitted.get(r.as_str()).is_some_and(|tg| visible(tg, &io.gate)) => {
                    docs.push(doc(format!("Argumento: `{}`.", arg.c)));
                    let r = id(r);
                    quote!(core::mem::size_of::<crate::types::#r>() as u32)
                }
                _ => {
                    docs.push(doc(format!(
                        "Argumento: `{}` ({} bytes; el tipo no se emite, el tamaño va como número).",
                        arg.c, arg.size
                    )));
                    expr(&io.size, &ctx)
                }
            },
            (_, arg) => {
                if let Some(arg) = arg {
                    docs.push(doc(format!("Argumento: `{}`.", arg.c)));
                }
                unparen(expr(&io.size, &ctx))
            }
        };
        let n = id(name);
        let body = quote!(_IOC(#dir, #ty, #nr, #size));
        if params.is_empty() {
            items.push(quote! {
                #(#docs)*
                #cfg
                pub const #n: u32 = #body;
            });
        } else {
            items.push(quote! {
                #(#docs)*
                #cfg
                pub const fn #n(#(#params: u32),*) -> u32 {
                    #body
                }
            });
        }
    }
    let h1 = generated();
    let h2 = doc_mod("Números de ioctl. La codificación (`_IOC`) sale de las constantes generadas de");
    let h3 = doc_mod("include/uapi/asm-generic/ioctl.h; los tamaños de los argumentos que son tipos");
    let h4 = doc_mod("emitidos se calculan con `size_of`, así que quedan atados al layout verificado.");
    let d_ioc = doc("`_IOC(dir, type, nr, size)` del kernel.");
    render::file(
        "ioctl.rs",
        quote! {
            #h1
            #h2
            #h3
            #h4
            #![allow(non_upper_case_globals, non_snake_case)]

            #d_ioc
            pub const fn _IOC(dir: u32, ty: u32, nr: u32, size: u32) -> u32 {
                (dir << crate::consts::_IOC_DIRSHIFT)
                    | (ty << crate::consts::_IOC_TYPESHIFT)
                    | (nr << crate::consts::_IOC_NRSHIFT)
                    | (size << crate::consts::_IOC_SIZESHIFT)
            }

            #(#items)*
        },
    )
}
