//! midland-uapi-merge — junta el IR del manifiesto base con el IR de cada feature de Cargo.
//!
//! uso: midland-uapi-merge BASE.json SALIDA.json NOMBRE=FEATURE.json...
//!
//! Cada manifiesto se extrae por separado (el mismo extractor, el mismo kernel); esto junta los IR en
//! uno solo, que el backend convierte en un único crate `midland-uapi`:
//!   - Cada ítem (syscall, constante, ioctl, tipo) registra en `requested_by` qué manifiestos lo
//!     piden (`base` y/o el nombre de cada feature) y en `gate` las features que lo habilitan: vacío
//!     si lo pide la base (se emite sin `cfg`), o las features que lo piden si la base no lo pide.
//!   - Los ítems de la base quedan primero y en su orden; los de cada feature se agregan después.
//!     Así el crate con las features apagadas es el mismo que sin ellas.
//!   - Un ítem que la base y una feature piden con el mismo nombre tiene que ser idéntico en los dos
//!     IR; si no lo es (otro valor, otro layout, otro header), falla.
//!   - Los tipos anónimos se llaman `anon_<índice>` según el orden en que el extractor los encontró,
//!     así que el mismo nombre en dos IR es otro tipo. Se identifican por su estructura (header,
//!     línea, layout y campos, con los anónimos anidados resueltos igual): si la base ya tiene uno
//!     idéntico se usa ese nombre; si no, pasa a `anon_<feature>_<índice>`.
use serde_json::{Map, Value, json};
use std::collections::{BTreeMap, HashMap};
use std::{env, fs, process::ExitCode};

fn die(msg: impl AsRef<str>) -> ! {
    eprintln!("FALLA: {}", msg.as_ref());
    std::process::exit(1);
}

fn load(path: &str) -> Value {
    let ir: Value = serde_json::from_str(&fs::read_to_string(path).unwrap_or_else(|e| die(format!("{path}: {e}"))))
        .unwrap_or_else(|e| die(format!("{path}: IR inválido: {e}")));
    if ir["schema"] != "midland-uapi/1" {
        die(format!("{path}: schema del IR no soportado: {}", ir["schema"]));
    }
    if ir.get("features").is_some() {
        die(format!("{path}: ya es un IR juntado; se juntan IR del extractor"));
    }
    ir
}

/// Las secciones del IR con ítems, y el campo que los nombra.
const SECTIONS: &[(&str, &str)] = &[
    ("types", "tag"),
    ("syscalls", "name"),
    ("constants", "name"),
    ("ioctls", "name"),
];

/// Cambia el nombre de cada record referenciado dentro de un descriptor de tipo (`kind: record`,
/// a cualquier profundidad de punteros y arreglos) y en el `arg.record` de un ioctl.
fn rename_refs(v: &mut Value, map: &HashMap<String, String>) {
    match v {
        Value::Object(o) => {
            if o.get("kind").and_then(Value::as_str) == Some("record")
                && let Some(Value::String(t)) = o.get_mut("tag")
                && let Some(n) = map.get(t.as_str())
            {
                *t = n.clone();
            }
            if let Some(Value::String(t)) = o.get_mut("record")
                && let Some(n) = map.get(t.as_str())
            {
                *t = n.clone();
            }
            for (_, x) in o.iter_mut() {
                rename_refs(x, map);
            }
        }
        Value::Array(a) => a.iter_mut().for_each(|x| rename_refs(x, map)),
        _ => {}
    }
}

/// Firma estructural de un tipo anónimo: todo menos el nombre, con los records anónimos anidados
/// reemplazados por su propia firma. Dos anónimos con la misma firma son el mismo tipo en C.
fn anon_sig(tag: &str, types: &HashMap<String, Value>, memo: &mut HashMap<String, String>, depth: usize) -> String {
    if let Some(s) = memo.get(tag) {
        return s.clone();
    }
    if depth > 64 {
        die(format!(
            "{tag}: anidamiento de tipos anónimos demasiado profundo (¿un ciclo?)"
        ));
    }
    let t = types
        .get(tag)
        .unwrap_or_else(|| die(format!("referencia a un tipo que no está en el IR: {tag}")));
    let mut t = t.clone();
    t.as_object_mut().unwrap().remove("tag");
    fn subst(v: &mut Value, types: &HashMap<String, Value>, memo: &mut HashMap<String, String>, depth: usize) {
        match v {
            Value::Object(o) => {
                if o.get("kind").and_then(Value::as_str) == Some("record") {
                    let tag = o.get("tag").and_then(Value::as_str).unwrap_or("").to_string();
                    if types.get(&tag).is_some_and(|t| t["anonymous"] == true) {
                        o.insert(
                            "tag".into(),
                            Value::String(format!("<{}>", anon_sig(&tag, types, memo, depth + 1))),
                        );
                    }
                }
                for (_, x) in o.iter_mut() {
                    subst(x, types, memo, depth);
                }
            }
            Value::Array(a) => a.iter_mut().for_each(|x| subst(x, types, memo, depth)),
            _ => {}
        }
    }
    subst(&mut t, types, memo, depth);
    let s = t.to_string();
    memo.insert(tag.to_string(), s.clone());
    s
}

fn by_tag(ir: &Value) -> HashMap<String, Value> {
    ir["types"]
        .as_array()
        .map(Vec::as_slice)
        .unwrap_or(&[])
        .iter()
        .map(|t| {
            (
                t["tag"]
                    .as_str()
                    .unwrap_or_else(|| die(format!("tipo sin tag: {t}")))
                    .to_string(),
                t.clone(),
            )
        })
        .collect()
}

/// El ítem sin las marcas de procedencia, para comparar el de la base con el de una feature.
fn bare(v: &Value) -> Value {
    let mut v = v.clone();
    if let Some(o) = v.as_object_mut() {
        o.remove("gate");
        o.remove("requested_by");
    }
    v
}

fn push_str(v: &mut Value, key: &str, s: &str) {
    let a = v[key].as_array_mut().unwrap_or_else(|| die(format!("falta '{key}'")));
    if !a.iter().any(|x| x == s) {
        a.push(Value::String(s.into()));
    }
}

fn main() -> ExitCode {
    let args: Vec<String> = env::args().collect();
    if args.len() < 4 {
        eprintln!("uso: midland-uapi-merge BASE.json SALIDA.json NOMBRE=FEATURE.json...");
        return ExitCode::from(2);
    }
    let mut out = load(&args[1]);
    let kernel = out["kernel"].clone();

    // La base: todo ítem sin gate, pedido por `base`.
    for (sec, _) in SECTIONS {
        for it in out[*sec]
            .as_array_mut()
            .unwrap_or_else(|| die(format!("IR base sin '{sec}'")))
        {
            let o = it
                .as_object_mut()
                .unwrap_or_else(|| die(format!("ítem inválido en '{sec}'")));
            o.insert("gate".into(), json!([]));
            o.insert("requested_by".into(), json!(["base"]));
        }
    }

    let mut features = Vec::new();
    let mut seen_names = Vec::new();
    for spec in &args[3..] {
        let (name, path) = spec
            .split_once('=')
            .unwrap_or_else(|| die(format!("`{spec}`: se espera NOMBRE=FEATURE.json")));
        if name.is_empty()
            || name == "base"
            || !name
                .bytes()
                .all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'_')
            || !name.as_bytes()[0].is_ascii_lowercase()
        {
            die(format!(
                "`{name}`: el nombre de una feature va en [a-z][a-z0-9_]* y no puede ser `base`"
            ));
        }
        if seen_names.contains(&name) {
            die(format!("feature repetida: {name}"));
        }
        seen_names.push(name);
        let mut ir = load(path);
        if ir["kernel"] != kernel {
            die(format!(
                "{path}: otro kernel ({}) que la base ({kernel}); los IR se juntan sobre el mismo",
                ir["kernel"]
            ));
        }

        // Los anónimos de la feature: el nombre del idéntico que ya está en el IR juntado, o uno nuevo.
        let merged_types = by_tag(&out);
        let mut memo_m = HashMap::new();
        let mut known: BTreeMap<String, String> = BTreeMap::new(); // firma → nombre en el IR juntado
        for t in out["types"].as_array().unwrap() {
            if t["anonymous"] == true {
                let tag = t["tag"].as_str().unwrap();
                known
                    .entry(anon_sig(tag, &merged_types, &mut memo_m, 0))
                    .or_insert_with(|| tag.to_string());
            }
        }
        let ftypes = by_tag(&ir);
        let mut memo_f = HashMap::new();
        let mut rename = HashMap::new();
        let (mut reused, mut renamed) = (0, 0);
        for t in ir["types"].as_array().unwrap() {
            if t["anonymous"] != true {
                continue;
            }
            let tag = t["tag"].as_str().unwrap();
            let sig = anon_sig(tag, &ftypes, &mut memo_f, 0);
            let new = match known.get(&sig) {
                Some(n) => {
                    reused += 1;
                    n.clone()
                }
                None => {
                    renamed += 1;
                    let idx = tag
                        .strip_prefix("anon_")
                        .unwrap_or_else(|| die(format!("anónimo con nombre inesperado: {tag}")));
                    format!("anon_{name}_{idx}")
                }
            };
            rename.insert(tag.to_string(), new);
        }
        // Los nombres nuevos no pueden pisar uno que ya existe.
        for new in rename.values() {
            if merged_types.contains_key(new) && !known.values().any(|k| k == new) {
                die(format!("el anónimo renombrado `{new}` choca con un tipo del IR"));
            }
        }
        for (sec, _) in SECTIONS {
            for it in ir[*sec]
                .as_array_mut()
                .unwrap_or_else(|| die(format!("{path}: sin '{sec}'")))
            {
                if *sec == "types"
                    && let Some(n) = it["tag"].as_str().and_then(|t| rename.get(t)).cloned()
                {
                    it["tag"] = Value::String(n);
                }
                rename_refs(it, &rename);
            }
        }

        let mut counts = Map::new();
        for (sec, key) in SECTIONS {
            let idx: HashMap<String, usize> = out[*sec]
                .as_array()
                .unwrap()
                .iter()
                .enumerate()
                .map(|(k, it)| (it[*key].as_str().unwrap_or("").to_string(), k))
                .collect();
            let (mut shared, mut only) = (0, 0);
            let items = ir[*sec].as_array().unwrap().clone();
            for it in items {
                let n = it[*key]
                    .as_str()
                    .unwrap_or_else(|| die(format!("{path}: ítem de '{sec}' sin '{key}'")))
                    .to_string();
                match idx.get(&n) {
                    Some(&k) => {
                        let have = &mut out[*sec][k];
                        if bare(have) != it {
                            die(format!(
                                "{sec} `{n}`: la base (o una feature anterior) y la feature `{name}` lo piden con \
                                         definiciones distintas:\n  antes: {}\n  {name}: {it}",
                                bare(have)
                            ));
                        }
                        push_str(have, "requested_by", name);
                        if !have["gate"].as_array().unwrap().is_empty() {
                            push_str(have, "gate", name);
                        }
                        shared += 1;
                    }
                    None => {
                        let mut it = it;
                        it["gate"] = json!([name]);
                        it["requested_by"] = json!([name]);
                        out[*sec].as_array_mut().unwrap().push(it);
                        only += 1;
                    }
                }
            }
            counts.insert(sec.to_string(), json!({"shared": shared, "only": only}));
        }
        println!(
            "    feature {name}: {}",
            counts
                .iter()
                .map(|(k, v)| format!(
                    "{k} {} (+{} sólo de {name})",
                    v["shared"].as_i64().unwrap() + v["only"].as_i64().unwrap(),
                    v["only"]
                ))
                .collect::<Vec<_>>()
                .join(", ")
        );
        println!("      anónimos: {reused} iguales a uno ya emitido, {renamed} renombrados a anon_{name}_*");
        features.push(json!({
            "name": name, "manifest": ir["manifest"], "extractor": ir["extractor"], "coverage": ir["coverage"],
            "items": counts, "anon_renamed": rename.iter().collect::<BTreeMap<_, _>>(),
        }));
    }
    out.as_object_mut()
        .unwrap()
        .insert("features".into(), Value::Array(features));
    fs::write(&args[2], serde_json::to_string_pretty(&out).unwrap())
        .unwrap_or_else(|e| die(format!("{}: {e}", args[2])));
    println!("==> IR juntado en {}", args[2]);
    ExitCode::SUCCESS
}
