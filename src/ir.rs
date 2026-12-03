//! El IR del generador (`UAPI.merged.json`, schema `midland-uapi/1`), tipado.
//!
//! Cada campo que el backend lee es un campo de un struct: si el IR no lo trae o trae otro tipo, falla al
//! deserializar con la ruta del campo (`syscalls[12].params[0].type: missing field 'size'`), antes de emitir nada.
//! Son opcionales sólo los campos que el IR omite a propósito:
//! - `gate`: ausente en el IR de un solo manifiesto (= la base, sin `cfg`).
//! - `desde`: ausente = el ítem ya estaba en el piso de la disponibilidad (v4.0).
//! - `sondeo`: sólo las syscalls que el manifiesto sabe probar.
//! - `manifest`, `returns.evidence`, `arg`, `arg.record`, `bit_width`: el IR los deja en `null` cuando no aplican.
//!
//! Los campos que el backend no lee (`requested_by`, `c` de un tipo, `extractor`, …) se ignoran: el IR puede crecer
//! sin cambiar el schema (así llegó `desde`), y eso no tiene que romper el backend.

use serde::{Deserialize, Serialize};
use serde_json::{Map, Number, Value};
use std::fmt;

pub const SCHEMA: &str = "midland-uapi/1";

#[derive(Deserialize)]
pub struct Ir {
    pub kernel: Kernel,
    #[serde(default)]
    pub manifest: Option<Manifest>,
    /// Una por manifiesto además del base; vacío en el IR de un solo manifiesto.
    #[serde(default)]
    pub features: Vec<Feature>,
    pub coverage: Coverage,
    /// El piso y las versiones del kernel que leyó core-generator para calcular `desde`. Sin esto el crate no tendría
    /// el @available: un IR sin disponibilidad (`-Ddisponibilidad=disabled`) no sirve para el crate.
    pub disponibilidad: Disponibilidad,
    pub syscalls: Vec<Syscall>,
    pub types: Vec<Record>,
    pub constants: Vec<Constant>,
    pub ioctls: Vec<Ioctl>,
}

#[derive(Deserialize, Serialize)]
pub struct Kernel {
    pub rev: String,
    pub arch: String,
    /// Lo demás (`config`, …): sólo va a COVERAGE.json.
    #[serde(flatten)]
    pub rest: Map<String, Value>,
}

#[derive(Deserialize, Serialize)]
pub struct Manifest {
    pub path: String,
    pub sha256: String,
}

#[derive(Deserialize)]
pub struct Feature {
    pub name: String,
    pub manifest: Manifest,
    /// Lo que pide el manifiesto de la feature: sólo va a COVERAGE.json.
    pub items: Value,
}

#[derive(Deserialize)]
pub struct Coverage {
    pub skipped_macros: Vec<Value>,
}

#[derive(Deserialize)]
pub struct Disponibilidad {
    pub piso: Version,
    pub versiones: Vec<Version>,
}

/// Una versión del kernel, `"MAYOR.MENOR"` en el IR.
#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Debug, Deserialize)]
#[serde(try_from = "String")]
pub struct Version {
    pub major: u16,
    pub minor: u16,
}

impl TryFrom<String> for Version {
    type Error = String;
    fn try_from(s: String) -> Result<Self, String> {
        s.split_once('.')
            .and_then(|(a, b)| Some((a.parse().ok()?, b.parse().ok()?)))
            .map(|(major, minor)| Version { major, minor })
            .ok_or_else(|| format!("versión del kernel inválida '{s}': se esperaba \"MAYOR.MENOR\""))
    }
}

impl fmt::Display for Version {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{}.{}", self.major, self.minor)
    }
}

// ── syscalls ─────────────────────────────────────────────────────────────────

#[derive(Deserialize)]
pub struct Syscall {
    pub name: String,
    pub nr: u64,
    pub noreturn: bool,
    pub source: Source,
    pub returns: Returns,
    pub params: Vec<Param>,
    #[serde(default)]
    pub gate: Vec<String>,
    #[serde(default)]
    pub desde: Option<Version>,
    /// Los argumentos de una llamada inválida y sin efectos: `ENOSYS` es que el kernel no la tiene.
    #[serde(default)]
    pub sondeo: Option<Vec<u64>>,
}

#[derive(Deserialize)]
pub struct Source {
    pub file: String,
    pub line: u64,
}

#[derive(Deserialize)]
pub struct Returns {
    pub new_fd: bool,
    #[serde(default)]
    pub evidence: Option<String>,
}

#[derive(Deserialize)]
pub struct Param {
    pub name: String,
    #[serde(rename = "type")]
    pub ty: Ty,
    pub direction: String,
    pub flags: Vec<String>,
}

impl Param {
    pub fn has(&self, flag: &str) -> bool {
        self.flags.iter().any(|f| f == flag)
    }
}

/// Un tipo de C, como lo describe el IR.
#[derive(Deserialize)]
#[serde(tag = "kind", rename_all = "lowercase")]
pub enum Ty {
    Void,
    Int {
        size: u64,
        signed: bool,
    },
    Float {
        size: u64,
    },
    Ptr {
        pointee: Box<Ty>,
        #[serde(rename = "const")]
        is_const: bool,
        user: bool,
    },
    Funcptr,
    Array {
        elem: Box<Ty>,
        count: i64,
    },
    Record {
        tag: String,
    },
}

// ── tipos ────────────────────────────────────────────────────────────────────

#[derive(Deserialize)]
pub struct Record {
    pub tag: String,
    pub kind: RecordKind,
    pub header: String,
    pub line: u64,
    pub size: u64,
    pub align: u64,
    pub fields: Vec<Field>,
    pub incomplete: bool,
    pub packed: bool,
    /// Si está en include/uapi (lo que exporta `headers_install`).
    pub uapi: bool,
    #[serde(default)]
    pub gate: Vec<String>,
}

#[derive(Deserialize, Clone, Copy, PartialEq, Eq)]
#[serde(rename_all = "lowercase")]
pub enum RecordKind {
    Struct,
    Union,
}

impl RecordKind {
    pub fn as_str(self) -> &'static str {
        match self {
            RecordKind::Struct => "struct",
            RecordKind::Union => "union",
        }
    }
}

#[derive(Deserialize)]
pub struct Field {
    /// Vacío si el campo es anónimo.
    pub name: String,
    pub offset_bits: u64,
    pub bit_width: Option<u64>,
    #[serde(rename = "type")]
    pub ty: Ty,
}

// ── constantes e ioctls ──────────────────────────────────────────────────────

#[derive(Deserialize)]
pub struct Constant {
    pub name: String,
    /// Un entero de 64 bits, con o sin signo (se verifica al emitir).
    pub value: Number,
    pub c: String,
    pub header: String,
    pub line: u64,
    #[serde(default)]
    pub gate: Vec<String>,
    #[serde(default)]
    pub desde: Option<Version>,
}

#[derive(Deserialize)]
pub struct Ioctl {
    pub name: String,
    pub c: String,
    pub header: String,
    pub line: u64,
    /// Los parámetros de la macro, si es una macro con parámetros (`const fn`).
    pub params: Vec<String>,
    pub dir: Expr,
    #[serde(rename = "type")]
    pub ty: Expr,
    pub nr: Expr,
    pub size: Expr,
    pub arg: Option<Arg>,
    #[serde(default)]
    pub gate: Vec<String>,
    #[serde(default)]
    pub desde: Option<Version>,
}

#[derive(Deserialize)]
pub struct Arg {
    pub c: String,
    /// El tag del struct del argumento, si es un struct.
    pub record: Option<String>,
    pub size: u64,
}

/// Un árbol de expresión de C sobre enteros (los campos de `_IOC`).
#[derive(Deserialize)]
#[serde(untagged)]
pub enum Expr {
    Int { int: Number },
    Param { param: String },
    Unary { op: String, a: Box<Expr> },
    Binary { op: String, l: Box<Expr>, r: Box<Expr> },
}

// ── lectura ──────────────────────────────────────────────────────────────────

#[derive(Deserialize)]
struct Head {
    schema: String,
}

/// Lee y valida el IR. El schema se mira primero: con otro schema, los errores de campos serían ruido.
pub fn load(path: &str) -> Result<Ir, String> {
    let text = std::fs::read_to_string(path).map_err(|e| format!("{path}: {e}"))?;
    let head: Head = serde_json::from_str(&text).map_err(|e| format!("{path}: IR inválido: {e}"))?;
    if head.schema != SCHEMA {
        return Err(format!(
            "{path}: schema del IR no soportado: '{}' (se espera '{SCHEMA}')",
            head.schema
        ));
    }
    let de = &mut serde_json::Deserializer::from_str(&text);
    serde_path_to_error::deserialize(de).map_err(|e| {
        let at = match e.path().to_string() {
            p if p == "." => "la raíz".to_string(),
            p => format!("`{p}`"),
        };
        format!("{path}: IR inválido en {at}: {}", e.inner())
    })
}
