//! disponible.rs: el @available de Midland, desde el `desde` y el `sondeo` del IR.
//!
//! Midland soporta Linux desde el piso del IR (`disponibilidad.piso`, hoy v4.0). Lo que entró después:
//! - una syscall con `sondeo`: una prueba (`disponible::<Nombre>`) que sólo da `sondear` si el kernel la tiene, y la
//!   syscall se llama a través de ella (la función de raw.rs queda deprecada).
//! - una syscall sin `sondeo`: sólo su versión, en `disponible::desde`. No se inventa un sondeo: el que sabe cómo
//!   probarla sin efectos es el manifiesto de core-generator, y una prueba sin `sondear` no se podría obtener.
//! - una constante o un ioctl: su versión, en `disponible::desde`. No hay sondeo genérico para un ioctl (pide su
//!   dispositivo).

use super::syscalls;
use crate::die;
use crate::ident::id;
use crate::ir::{Ir, Syscall, Version};
use crate::render;
use crate::tokens::{cfg, doc, doc_mod, generated};
use proc_macro2::{Literal, TokenStream};
use quote::quote;
use std::collections::BTreeSet;

/// `read_write` → `ReadWrite`: el nombre de la prueba de disponibilidad de una syscall.
pub fn probe_name(name: &str) -> String {
    name.split('_')
        .map(|w| {
            let mut c = w.chars();
            c.next()
                .map(|f| f.to_ascii_uppercase().to_string() + c.as_str())
                .unwrap_or_default()
        })
        .collect()
}

/// Los argumentos del sondeo de una syscall que entró después del piso y el manifiesto sabe probar.
pub fn probe(sc: &Syscall) -> Option<&[u64]> {
    sc.desde.and(sc.sondeo.as_deref())
}

fn version(v: Version) -> TokenStream {
    let (ma, mi) = (Literal::u16_unsuffixed(v.major), Literal::u16_unsuffixed(v.minor));
    quote!(Version { mayor: #ma, menor: #mi })
}

pub struct Disponible {
    pub file: String,
    /// Las syscalls con `desde` y sin `sondeo`: van sólo con su versión.
    pub unprobed: Vec<String>,
    /// Las syscalls con prueba.
    pub probes: usize,
    /// Las entradas de `disponible::desde`.
    pub in_desde: usize,
}

/// Cada `desde` es una de las versiones que leyó core-generator, y posterior al piso.
fn check_version(ir: &Ir, what: &str, v: Version) {
    let d = &ir.disponibilidad;
    if v <= d.piso || !d.versiones.contains(&v) {
        die(format!(
            "{what}: desde {v}, que no es una versión posterior al piso ({}) entre las que leyó core-generator",
            d.piso
        ));
    }
}

pub fn emit(ir: &Ir) -> Disponible {
    let mut probes = Vec::new();
    let mut unprobed = Vec::new();
    let mut desde = Vec::new();
    let mut names = BTreeSet::new();
    let mut add_desde = |name: &str, v: Version, gate: &[String], extra: TokenStream| {
        if !names.insert(name.to_string()) {
            die(format!(
                "disponible::desde::{name} está dos veces (una constante, un ioctl o una syscall)"
            ));
        }
        let (n, v, cfg) = (id(name), version(v), cfg(gate));
        desde.push(quote! {
            #extra
            #cfg
            pub const #n: Version = #v;
        });
    };
    for c in &ir.constants {
        if let Some(v) = c.desde {
            check_version(ir, &format!("la constante {}", c.name), v);
            add_desde(&c.name, v, &c.gate, quote!());
        }
    }
    for io in &ir.ioctls {
        if let Some(v) = io.desde {
            check_version(ir, &format!("el ioctl {}", io.name), v);
            add_desde(&io.name, v, &io.gate, quote!());
        }
    }
    for sc in &ir.syscalls {
        let name = &sc.name;
        let Some(v) = sc.desde else {
            if sc.sondeo.is_some() {
                eprintln!("aviso: la syscall {name} trae `sondeo` pero no `desde` (está en el piso): no lleva prueba");
            }
            continue;
        };
        check_version(ir, &format!("la syscall {name}"), v);
        let Some(sondeo) = probe(sc) else {
            let d = doc(format!(
                "La syscall `{name}` (nr {}): el manifiesto no trae sondeo, así que no tiene prueba; `raw::{name}` \
                 devuelve `-ENOSYS` en un kernel anterior.",
                sc.nr
            ));
            add_desde(name, v, &sc.gate, d);
            unprobed.push(name.clone());
            continue;
        };
        let n = sc.params.len();
        if sondeo.len() != n {
            die(format!(
                "el sondeo de {name} tiene {} argumentos y la syscall {n}",
                sondeo.len()
            ));
        }
        let syscalls::Sig {
            decl,
            sysn,
            nr: nr_l,
            args,
            ..
        } = syscalls::sig(sc);
        let fname = id(name);
        let cfg = cfg(&sc.gate);
        let tipo_s = probe_name(name);
        let tipo = id(&tipo_s);
        let probe: Vec<_> = sondeo.iter().map(|a| Literal::u64_unsuffixed(*a)).collect();
        let shown = sondeo.iter().map(u64::to_string).collect::<Vec<_>>().join(",");
        let d1 = doc(format!(
            "`{name}` (nr {}): desde Linux {v}. Sólo se obtiene con [`{tipo_s}::sondear`], así no se puede llamar en un kernel",
            sc.nr
        ));
        let d2 = doc("que no la tiene.");
        let d3 = doc(format!(
            "Llama `{name}` con argumentos inválidos y sin efectos ({shown}): `ENOSYS` es que el kernel no la tiene."
        ));
        let dv = version(v);
        probes.push(quote! {
            #d1
            #d2
            #cfg
            #[derive(Clone, Copy, Debug)]
            pub struct #tipo(());

            #cfg
            impl #tipo {
                pub const DESDE: Version = #dv;

                #d3
                pub fn sondear() -> Option<Self> {
                    let r = unsafe { #sysn(#nr_l #(, #probe)*) } as isize;
                    if r == -ENOSYS { None } else { Some(Self(())) }
                }

                #[inline(always)]
                pub unsafe fn #fname(self #(, #decl)*) -> isize {
                    unsafe { #sysn(#nr_l #(, #args)*) as isize }
                }
            }
        });
    }
    let piso = ir.disponibilidad.piso;
    let h0 = generated();
    let h1 = doc_mod(format!(
        "El @available de Midland: lo que el kernel tiene que entender y entró después de la v{piso} (lo mínimo que"
    ));
    let h2 = doc_mod(
        "soporta Midland). Una syscall así se llama con su prueba, que sólo da `sondear` si el kernel la tiene.",
    );
    let dv = doc("Una versión del kernel de Linux.");
    let dp = doc("La versión más vieja del kernel que soporta Midland: lo que ya estaba acá no lleva `desde`.");
    let dd1 = doc(format!(
        "Desde qué versión existe cada constante, ioctl y syscall sin sondeo del IR que entró después de la v{piso}. Es"
    ));
    let dd2 = doc("dato: no hay sondeo genérico para un ioctl (pide su dispositivo).");
    let piso_v = version(piso);
    let file = render::file(
        "disponible.rs",
        quote! {
            #h0
            #h1
            #h2
            #![allow(clippy::missing_safety_doc)]
            #[allow(unused_imports)]
            use crate::types::*;
            #[allow(unused_imports)]
            use crate::arch::*;

            #dv
            #[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
            pub struct Version {
                pub mayor: u16,
                pub menor: u16,
            }

            #dp
            pub const PISO: Version = #piso_v;

            const ENOSYS: isize = 38;

            #(#probes)*

            #dd1
            #dd2
            #[allow(non_upper_case_globals)]
            pub mod desde {
                use super::Version;
                #(#desde)*
            }
        },
    );
    Disponible {
        file,
        unprobed,
        probes: probes.len(),
        in_desde: names.len(),
    }
}
