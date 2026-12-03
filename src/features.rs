//! Las features de Cargo: las que trae el IR contra las que declara el crate, y que cada ítem con `gate` sólo use
//! tipos que existen con sus mismas features.
//!
//! El IR marca cada ítem con `gate`: las features que lo habilitan. Vacío o ausente (el IR de un solo manifiesto) = la
//! base, sin `cfg`.

use crate::die;
use crate::ir::{Ir, Ty};
use serde::Deserialize;
use std::collections::{BTreeMap, BTreeSet};
use std::path::Path;

#[derive(Deserialize)]
struct CargoToml {
    package: Package,
    #[serde(default)]
    features: BTreeMap<String, toml::Value>,
}

#[derive(Deserialize)]
struct Package {
    name: String,
}

/// Las features que declara `<crate>/Cargo.toml`, sin `default` (la de Cargo, no la de un manifiesto). Falla si el
/// directorio no es el crate `midland-uapi`: el generador borra y escribe su `src/gen/`.
pub fn declared(crate_dir: &Path) -> BTreeSet<String> {
    let path = crate_dir.join("Cargo.toml");
    let text = std::fs::read_to_string(&path).unwrap_or_else(|e| die(format!("{}: {e}", path.display())));
    let toml: CargoToml = toml::from_str(&text).unwrap_or_else(|e| die(format!("{}: {e}", path.display())));
    if toml.package.name != "midland-uapi" {
        die(format!(
            "{}: el paquete es `{}`, no `midland-uapi`: el generador escribe sólo en el crate midland-uapi",
            path.display(),
            toml.package.name
        ));
    }
    toml.features.into_keys().filter(|f| f != "default").collect()
}

/// Las features del IR y las del Cargo.toml del crate tienen que ser las mismas, y si no, falla en las dos
/// direcciones:
/// - una feature del IR que el Cargo.toml no declara daría un `#[cfg(feature = "x")]` que nunca se cumple: el código
///   de ese manifiesto desaparecería del crate sin avisar (rustc sólo avisa `unexpected_cfgs`).
/// - una feature del Cargo.toml que el IR no trae se publicaría vacía: quien la activa cree que tiene algo y no tiene
///   nada. El IR publicado trae siempre todos los manifiestos; que falte uno es que el IR o el Cargo.toml están
///   desfasados, y cuál de los dos se arregla lo decide una persona, no el generador.
pub fn check_declared(ir: &Ir, declared: &BTreeSet<String>, cargo_toml: &Path) {
    let in_ir: BTreeSet<String> = ir.features.iter().map(|f| f.name.clone()).collect();
    let missing: Vec<_> = in_ir.difference(declared).collect();
    if !missing.is_empty() {
        die(format!(
            "el IR trae las features {missing:?}, que {} no declara en [features]: agregalas a mano",
            cargo_toml.display()
        ));
    }
    let extra: Vec<_> = declared.difference(&in_ir).collect();
    if !extra.is_empty() {
        die(format!(
            "{} declara las features {extra:?}, que el IR no trae: se publicarían vacías (¿un IR sin todos los \
             manifiestos?)",
            cargo_toml.display()
        ));
    }
    // Cada gate de cada ítem es una de las features del IR.
    let gates = ir
        .syscalls
        .iter()
        .flat_map(|x| &x.gate)
        .chain(ir.types.iter().flat_map(|x| &x.gate))
        .chain(ir.constants.iter().flat_map(|x| &x.gate))
        .chain(ir.ioctls.iter().flat_map(|x| &x.gate));
    for g in gates {
        if !in_ir.contains(g) {
            die(format!(
                "un ítem del IR tiene gate `{g}`, que no está entre las features del IR"
            ));
        }
    }
}

/// Un ítem con gate `user` puede usar un tipo con gate `dep` si el tipo existe cada vez que existe el ítem: el tipo es
/// de la base, o cada feature que habilita al ítem también habilita al tipo.
pub fn visible(dep: &[String], user: &[String]) -> bool {
    dep.is_empty() || (!user.is_empty() && user.iter().all(|f| dep.contains(f)))
}

/// Los records que nombra un tipo, a cualquier profundidad.
fn record_refs<'a>(t: &'a Ty, out: &mut Vec<&'a str>) {
    match t {
        Ty::Record { tag } => out.push(tag),
        Ty::Ptr { pointee: inner, .. } | Ty::Array { elem: inner, .. } => record_refs(inner, out),
        Ty::Void | Ty::Int { .. } | Ty::Float { .. } | Ty::Funcptr => {}
    }
}

/// Falla si un tipo o una syscall usa un tipo que no existe con las mismas features: lo que arrastra un ítem de una
/// feature y no está en la base tiene que estar bajo esa feature.
pub fn check_gates(ir: &Ir) {
    let gates: BTreeMap<&str, &[String]> = ir.types.iter().map(|t| (t.tag.as_str(), t.gate.as_slice())).collect();
    let check = |what: String, user: &[String], tys: Vec<&Ty>| {
        let mut refs = Vec::new();
        tys.into_iter().for_each(|t| record_refs(t, &mut refs));
        for r in refs {
            let dep = gates
                .get(r)
                .unwrap_or_else(|| die(format!("{what} usa `{r}`, que no está entre los tipos del IR")));
            if !visible(dep, user) {
                die(format!(
                    "{what} (features {user:?}) usa el tipo `{r}`, que sólo existe con {dep:?}"
                ));
            }
        }
    };
    for t in &ir.types {
        check(
            format!("el tipo `{}`", t.tag),
            &t.gate,
            t.fields.iter().map(|f| &f.ty).collect(),
        );
    }
    for sc in &ir.syscalls {
        check(
            format!("la syscall `{}`", sc.name),
            &sc.gate,
            sc.params.iter().map(|p| &p.ty).collect(),
        );
    }
}
