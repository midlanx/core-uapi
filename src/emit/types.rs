//! types.rs: structs y unions `repr(C)` con asserts de layout en tiempo de compilación contra los offsets que calculó
//! clang. Si no coinciden, el crate no compila.

use crate::die;
use crate::ident::id;
use crate::ir::{Ir, RecordKind};
use crate::render;
use crate::tokens::{cfg, doc, doc_mod, field_id, generated, lit, rust_ty};
use quote::quote;

pub struct Types {
    pub file: String,
    pub opaque: usize,
    pub asserts: usize,
}

pub fn emit(ir: &Ir) -> Types {
    let (mut items, mut opaque, mut asserts) = (Vec::new(), 0, 0);
    for t in &ir.types {
        let tag = id(&t.tag);
        let cfg = cfg(&t.gate);
        let (size_l, align_l) = (lit(t.size), lit(t.align));
        let has_bitfield = t.fields.iter().any(|f| f.bit_width.is_some());
        let mut docs = vec![doc(format!(
            "`{} {}` — {}:{}",
            t.kind.as_str(),
            t.tag,
            t.header,
            t.line
        ))];
        if t.incomplete {
            // Sin layout conocido: tipo opaco de tamaño cero, sólo usable detrás de un puntero.
            opaque += 1;
            docs.push(doc(
                "Incompleto en el kernel (sólo declaración adelantada): usar detrás de un puntero.",
            ));
            items.push(quote! {
                #(#docs)*
                #cfg
                #[repr(C)]
                pub struct #tag { _opaque: [u8; 0] }
            });
            continue;
        }
        if !t.uapi {
            docs.push(doc("OJO: no está en include/uapi; `headers_install` no la exporta."));
        }
        // Rust no tiene bitfields, y no admite packed + align > 1 juntos: opaco con el tamaño y la alineación exactos.
        let opaque_why = if has_bitfield {
            Some("tiene bitfields")
        } else if t.packed && t.align > 1 {
            Some("packed con alineación > 1")
        } else {
            None
        };
        if let Some(why) = opaque_why {
            opaque += 1;
            docs.push(doc(format!("Opaco: {why}.")));
            items.push(quote! {
                #(#docs)*
                #cfg
                #[repr(C, align(#align_l))]
                #[derive(Copy, Clone)]
                pub struct #tag { _opaque: [u8; #size_l] }
            });
        } else {
            let repr = if t.packed {
                quote!(C, packed)
            } else {
                quote!(C, align(#align_l))
            };
            let names: Vec<_> = t.fields.iter().enumerate().map(|(k, f)| field_id(f, k)).collect();
            let tys: Vec<_> = t.fields.iter().map(|f| rust_ty(&f.ty)).collect();
            let item = match t.kind {
                RecordKind::Union => quote!(pub union #tag { #(pub #names: #tys,)* }),
                RecordKind::Struct => quote!(pub struct #tag { #(pub #names: #tys,)* }),
            };
            items.push(quote! {
                #(#docs)*
                #cfg
                #[repr(#repr)]
                #[derive(Copy, Clone)]
                #item
            });
            for (f, name) in t.fields.iter().zip(&names) {
                if f.offset_bits % 8 != 0 {
                    die(format!("{tag}.{name}: offset no alineado a byte sin ser bitfield"));
                }
                let off = lit(f.offset_bits / 8);
                items.push(quote! {
                    #cfg
                    const _: () = assert!(core::mem::offset_of!(#tag, #name) == #off);
                });
                asserts += 1;
            }
        }
        items.push(quote! {
            #cfg
            const _: () = assert!(core::mem::size_of::<#tag>() == #size_l);
            #cfg
            const _: () = assert!(core::mem::align_of::<#tag>() == #align_l);
        });
        asserts += 2;
    }
    let gen_h = generated();
    let h = doc_mod("Cada tipo lleva asserts de layout contra lo que calculó clang al compilar el kernel.");
    let file = render::file(
        "types.rs",
        quote! {
            #gen_h
            #h
            #![allow(non_camel_case_types, non_snake_case, dead_code)]
            #(#items)*
        },
    );
    Types { file, opaque, asserts }
}
