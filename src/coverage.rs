//! COVERAGE.json (en src/gen/): qué emitió el generador, para mirar sin leer el Rust generado.

use crate::emit::{disponible::Disponible, syscalls::Syscalls, types::Types};
use crate::ir::Ir;
use serde_json::{Value, json};

pub fn json(ir: &Ir, t: &Types, s: &Syscalls, d: &Disponible) -> String {
    let mut coverage = json!({
        "kernel": ir.kernel,
        "syscalls": ir.syscalls.len(), "types": ir.types.len(), "opaque_types": t.opaque, "layout_asserts": t.asserts,
        "owned": s.owned_ok, "owned_skipped": s.owned_skip,
        "constants": ir.constants.len(), "ioctls": ir.ioctls.len(),
        "skipped_macros": ir.coverage.skipped_macros.len(),
        "manifest": ir.manifest,
        "disponible": {"piso": ir.disponibilidad.piso.to_string(), "probes": d.probes, "desde": d.in_desde,
            "unprobed": d.unprobed},
    });
    if !ir.features.is_empty() {
        let per: Vec<Value> = ir
            .features
            .iter()
            .map(|f| {
                let name = &f.name;
                let only = |gates: Vec<&Vec<String>>| gates.into_iter().filter(|g| g.contains(name)).count();
                json!({"name": name, "manifest": f.manifest, "items": f.items, "gated": {
                    "syscalls": only(ir.syscalls.iter().map(|x| &x.gate).collect()),
                    "types": only(ir.types.iter().map(|x| &x.gate).collect()),
                    "constants": only(ir.constants.iter().map(|x| &x.gate).collect()),
                    "ioctls": only(ir.ioctls.iter().map(|x| &x.gate).collect()),
                }})
            })
            .collect();
        coverage["features"] = Value::Array(per);
    }
    serde_json::to_string_pretty(&coverage).expect("COVERAGE.json se serializa")
}
