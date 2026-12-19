//! Generates `forge_sdk::services` from the schemas of the services a plugin
//! builds against.
//!
//! FORGE_SCHEMA is a path list (like PATH) of `<name>.forge.json` files and/or
//! directories containing them: what forge_add_services writes, and what an
//! application or a library ships for plugin authors. Each record becomes a
//! struct, each event a unit struct implementing `Event`, each service a
//! module with one typed function per method.
//!
//! No dependencies: the schema is read by the small JSON reader below.
use std::{collections::BTreeMap, env, fmt::Write as _, fs, path::PathBuf};

fn main() {
    println!("cargo:rerun-if-env-changed=FORGE_SCHEMA");
    let mut schemas = Vec::new();
    if let Some(list) = env::var_os("FORGE_SCHEMA") {
        for path in env::split_paths(&list).filter(|p| !p.as_os_str().is_empty()) {
            println!("cargo:rerun-if-changed={}", path.display());
            let mut files: Vec<PathBuf> = if path.is_dir() {
                fs::read_dir(&path)
                    .unwrap_or_else(|e| panic!("cannot read {}: {e}", path.display()))
                    .map(|entry| entry.unwrap().path())
                    .filter(|p| p.to_string_lossy().ends_with(".forge.json"))
                    .collect()
            } else {
                vec![path]
            };
            files.sort();
            for file in files {
                println!("cargo:rerun-if-changed={}", file.display());
                let text = fs::read_to_string(&file).unwrap_or_else(|e| panic!("cannot read {}: {e}", file.display()));
                let json = Json::parse(&text).unwrap_or_else(|e| panic!("{}: invalid JSON: {e}", file.display()));
                schemas.push(Schema::from_json(&json).unwrap_or_else(|e| panic!("{}: {e}", file.display())));
            }
        }
    }
    let code = generate(&schemas).unwrap_or_else(|e| panic!("FORGE_SCHEMA: {e}"));
    let out = PathBuf::from(env::var("OUT_DIR").unwrap()).join("services.rs");
    fs::write(out, code).unwrap();
}

// ---------------------------------------------------------------- JSON

#[derive(Debug, Clone, PartialEq)]
enum Json {
    Null,
    Bool(bool),
    Number(f64),
    String(String),
    Array(Vec<Json>),
    Object(Vec<(String, Json)>),
}

impl Json {
    fn parse(text: &str) -> Result<Json, String> {
        let mut p = Parser { s: text.as_bytes(), i: 0 };
        let v = p.value(0)?;
        p.ws();
        if p.i != p.s.len() {
            return Err(format!("trailing characters at byte {}", p.i));
        }
        Ok(v)
    }
    fn get(&self, key: &str) -> Option<&Json> {
        match self {
            Json::Object(fields) => fields.iter().find(|(k, _)| k == key).map(|(_, v)| v),
            _ => None,
        }
    }
}

struct Parser<'a> {
    s: &'a [u8],
    i: usize,
}

impl Parser<'_> {
    fn ws(&mut self) {
        while self.i < self.s.len() && matches!(self.s[self.i], b' ' | b'\t' | b'\n' | b'\r') {
            self.i += 1;
        }
    }
    fn err<T>(&self, what: &str) -> Result<T, String> {
        Err(format!("{what} at byte {}", self.i))
    }
    fn eat(&mut self, lit: &str) -> bool {
        if self.s[self.i..].starts_with(lit.as_bytes()) {
            self.i += lit.len();
            true
        } else {
            false
        }
    }
    fn value(&mut self, depth: usize) -> Result<Json, String> {
        if depth > 64 {
            return self.err("nested too deep");
        }
        self.ws();
        match self.s.get(self.i) {
            None => self.err("unexpected end"),
            Some(b'{') => {
                self.i += 1;
                let mut fields = Vec::new();
                self.ws();
                if self.eat("}") {
                    return Ok(Json::Object(fields));
                }
                loop {
                    self.ws();
                    let key = match self.value(depth + 1)? {
                        Json::String(k) => k,
                        _ => return self.err("expected a key"),
                    };
                    self.ws();
                    if !self.eat(":") {
                        return self.err("expected ':'");
                    }
                    fields.push((key, self.value(depth + 1)?));
                    self.ws();
                    if self.eat("}") {
                        return Ok(Json::Object(fields));
                    }
                    if !self.eat(",") {
                        return self.err("expected ',' or '}'");
                    }
                }
            }
            Some(b'[') => {
                self.i += 1;
                let mut items = Vec::new();
                self.ws();
                if self.eat("]") {
                    return Ok(Json::Array(items));
                }
                loop {
                    items.push(self.value(depth + 1)?);
                    self.ws();
                    if self.eat("]") {
                        return Ok(Json::Array(items));
                    }
                    if !self.eat(",") {
                        return self.err("expected ',' or ']'");
                    }
                }
            }
            Some(b'"') => {
                self.i += 1;
                let mut out: Vec<u8> = Vec::new();
                loop {
                    let Some(&c) = self.s.get(self.i) else { return self.err("unterminated string") };
                    self.i += 1;
                    match c {
                        b'"' => break,
                        b'\\' => {
                            let Some(&e) = self.s.get(self.i) else { return self.err("unterminated string") };
                            self.i += 1;
                            let ch = match e {
                                b'"' => '"',
                                b'\\' => '\\',
                                b'/' => '/',
                                b'b' => '\u{8}',
                                b'f' => '\u{c}',
                                b'n' => '\n',
                                b'r' => '\r',
                                b't' => '\t',
                                b'u' => {
                                    let mut cp = self.hex4()?;
                                    if (0xD800..0xDC00).contains(&cp) {
                                        if !self.eat("\\u") {
                                            return self.err("lone surrogate");
                                        }
                                        let lo = self.hex4()?;
                                        if !(0xDC00..0xE000).contains(&lo) {
                                            return self.err("lone surrogate");
                                        }
                                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                                    }
                                    match char::from_u32(cp) {
                                        Some(ch) => ch,
                                        None => return self.err("invalid \\u escape"),
                                    }
                                }
                                _ => return self.err("invalid escape"),
                            };
                            let mut buf = [0u8; 4];
                            out.extend_from_slice(ch.encode_utf8(&mut buf).as_bytes());
                        }
                        c if c < 0x20 => return self.err("control character in a string"),
                        c => out.push(c),
                    }
                }
                String::from_utf8(out).map(Json::String).map_err(|_| format!("invalid UTF-8 before byte {}", self.i))
            }
            Some(b't') if self.eat("true") => Ok(Json::Bool(true)),
            Some(b'f') if self.eat("false") => Ok(Json::Bool(false)),
            Some(b'n') if self.eat("null") => Ok(Json::Null),
            Some(_) => {
                let start = self.i;
                while self.i < self.s.len() && matches!(self.s[self.i], b'-' | b'+' | b'.' | b'e' | b'E' | b'0'..=b'9')
                {
                    self.i += 1;
                }
                std::str::from_utf8(&self.s[start..self.i])
                    .ok()
                    .and_then(|t| t.parse::<f64>().ok())
                    .map(Json::Number)
                    .ok_or_else(|| format!("invalid value at byte {start}"))
            }
        }
    }
    fn hex4(&mut self) -> Result<u32, String> {
        let digits = self.s.get(self.i..self.i + 4).ok_or_else(|| format!("short \\u escape at byte {}", self.i))?;
        let v = std::str::from_utf8(digits)
            .ok()
            .and_then(|t| u32::from_str_radix(t, 16).ok())
            .ok_or_else(|| format!("invalid \\u escape at byte {}", self.i))?;
        self.i += 4;
        Ok(v)
    }
}

// ---------------------------------------------------------------- the schema

/// The schema versions this crate reads (forge/schema.hpp).
const SCHEMA_VERSIONS: std::ops::RangeInclusive<u32> = 1..=5;

#[derive(Debug, Clone, PartialEq)]
struct Param {
    name: String,
    ty: String,
}

#[derive(Debug, Clone, PartialEq)]
struct Record {
    name: String,
    fields: Vec<Param>,
}

#[derive(Debug, Clone)]
struct Method {
    name: String,
    params: Vec<Param>,
    result: String,
    any_thread: bool,
    worker_only: bool,
    permissions: Vec<String>,
}

#[derive(Debug, Clone)]
struct Service {
    name: String,
    library: String,
    methods: Vec<Method>,
}

#[derive(Debug, Clone)]
struct Event {
    name: String,
    library: String,
    params: Vec<Param>,
}

#[derive(Debug, Clone, Default)]
struct Schema {
    records: Vec<Record>,
    services: Vec<Service>,
    events: Vec<Event>,
}

fn string(v: &Json, key: &str) -> Result<String, String> {
    match v.get(key) {
        Some(Json::String(s)) => Ok(s.clone()),
        None => Ok(String::new()),
        _ => Err(format!("'{key}' is not a string")),
    }
}

fn boolean(v: &Json, key: &str) -> Result<bool, String> {
    match v.get(key) {
        Some(Json::Bool(b)) => Ok(*b),
        None => Ok(false),
        _ => Err(format!("'{key}' is not a boolean")),
    }
}

fn array<'a>(v: &'a Json, key: &str) -> Result<&'a [Json], String> {
    match v.get(key) {
        Some(Json::Array(items)) => Ok(items),
        None => Ok(&[]),
        _ => Err(format!("'{key}' is not an array")),
    }
}

fn params(v: &Json, key: &str) -> Result<Vec<Param>, String> {
    array(v, key)?.iter().map(|p| Ok(Param { name: string(p, "name")?, ty: string(p, "type")? })).collect()
}

impl Schema {
    fn from_json(v: &Json) -> Result<Schema, String> {
        let version = match v.get("version") {
            Some(Json::Number(n)) if n.fract() == 0.0 && *n >= 0.0 => *n as u32,
            _ => return Err("not a forge schema (no version)".into()),
        };
        if !SCHEMA_VERSIONS.contains(&version) {
            return Err(format!(
                "schema version {version}, this forge-sdk reads versions {} to {}: update forge-sdk",
                SCHEMA_VERSIONS.start(),
                SCHEMA_VERSIONS.end()
            ));
        }
        let records = array(v, "records")?
            .iter()
            .map(|r| Ok(Record { name: string(r, "name")?, fields: params(r, "fields")? }))
            .collect::<Result<Vec<_>, String>>()?;
        let services = array(v, "services")?
            .iter()
            .map(|s| {
                let methods = array(s, "methods")?
                    .iter()
                    .map(|m| {
                        let permissions = array(m, "permissions")?
                            .iter()
                            .map(|p| match p {
                                Json::String(s) => Ok(s.clone()),
                                _ => Err("a permission is not a string".to_string()),
                            })
                            .collect::<Result<Vec<_>, String>>()?;
                        let result = string(m, "result")?;
                        Ok(Method {
                            name: string(m, "name")?,
                            params: params(m, "params")?,
                            result: if result.is_empty() { "void".into() } else { result },
                            any_thread: boolean(m, "any_thread")?,
                            worker_only: boolean(m, "worker_only")?,
                            permissions,
                        })
                    })
                    .collect::<Result<Vec<_>, String>>()?;
                Ok(Service { name: string(s, "name")?, library: string(s, "library")?, methods })
            })
            .collect::<Result<Vec<_>, String>>()?;
        let events = array(v, "events")?
            .iter()
            .map(|e| {
                Ok(Event { name: string(e, "name")?, library: string(e, "library")?, params: params(e, "params")? })
            })
            .collect::<Result<Vec<_>, String>>()?;
        Ok(Schema { records, services, events })
    }
}

// ---------------------------------------------------------------- types

#[derive(Debug, Clone, PartialEq)]
enum Ty {
    Void,
    I32,
    I64,
    F64,
    Bool,
    Str,
    Args,
    Bytes,
    List(Box<Ty>),
    Option(Box<Ty>),
    Record(String),
}

impl Ty {
    fn parse(text: &str, records: &BTreeMap<String, Record>) -> Result<Ty, String> {
        for (kind, make) in [("list<", Ty::List as fn(Box<Ty>) -> Ty), ("option<", Ty::Option)] {
            if let Some(inner) = text.strip_prefix(kind).and_then(|t| t.strip_suffix('>')) {
                return Ok(make(Box::new(Ty::parse(inner, records)?)));
            }
        }
        Ok(match text {
            "void" => Ty::Void,
            "i32" => Ty::I32,
            "i64" => Ty::I64,
            "f64" => Ty::F64,
            "bool" => Ty::Bool,
            "str" => Ty::Str,
            "args" => Ty::Args,
            "bytes" => Ty::Bytes,
            name if records.contains_key(name) => Ty::Record(name.to_string()),
            other => return Err(format!("unknown type '{other}'")),
        })
    }
    /// Crosses the boundary encoded: bytes and structured values.
    fn encoded(&self) -> bool {
        matches!(self, Ty::Bytes | Ty::List(_) | Ty::Option(_) | Ty::Record(_))
    }
}

/// A Rust identifier for `name`: keywords become raw identifiers (r#type),
/// and the few that cannot be raw get a trailing underscore.
fn ident(name: &str) -> String {
    const KEYWORDS: &[&str] = &[
        "abstract", "as", "async", "await", "become", "box", "break", "const", "continue", "do", "dyn", "else", "enum",
        "extern", "false", "final", "fn", "for", "gen", "if", "impl", "in", "let", "loop", "macro", "match", "mod",
        "move", "mut", "override", "priv", "pub", "ref", "return", "static", "struct", "trait", "true", "try", "type",
        "typeof", "unsafe", "unsized", "use", "virtual", "where", "while",
    ];
    if ["self", "Self", "super", "crate", "_"].contains(&name) {
        format!("{name}_")
    } else if KEYWORDS.contains(&name) {
        format!("r#{name}")
    } else {
        name.to_string()
    }
}

/// The Rust name of a record: CamelCase (lua_order -> LuaOrder).
fn record_name(name: &str) -> String {
    let mut out = String::new();
    let mut upper = true;
    for c in name.chars() {
        if c == '_' {
            upper = true;
            continue;
        }
        out.push(if upper { c.to_ascii_uppercase() } else { c });
        upper = false;
    }
    if out.is_empty() || out.starts_with(|c: char| c.is_ascii_digit()) {
        out.insert(0, 'R');
    }
    ident(&out)
}

/// The Rust name of an event: CamelCase of its segments (app.player_joined ->
/// AppPlayerJoined).
fn event_name(name: &str) -> String {
    record_name(&name.replace('.', "_"))
}

/// The owned Rust type of a value; records are named with `scope` in front
/// ("super::" from a service's module).
fn rust_type(t: &Ty, scope: &str) -> String {
    match t {
        Ty::I32 => "i32".into(),
        Ty::I64 => "i64".into(),
        Ty::F64 => "f64".into(),
        Ty::Bool => "bool".into(),
        Ty::Str => "String".into(),
        Ty::Bytes => "crate::codec::Bytes".into(),
        Ty::List(e) => format!("Vec<{}>", rust_type(e, scope)),
        Ty::Option(e) => format!("Option<{}>", rust_type(e, scope)),
        Ty::Record(n) => format!("{scope}{}", record_name(n)),
        Ty::Void | Ty::Args => "()".into(),
    }
}

/// The type a function takes a value of as: borrowed when encoded.
fn borrowed_type(t: &Ty, scope: &str) -> String {
    match t {
        Ty::Bytes => "&[u8]".into(),
        Ty::List(e) => format!("&[{}]", rust_type(e, scope)),
        Ty::Str => "&str".into(),
        Ty::Option(_) | Ty::Record(_) => format!("&{}", rust_type(t, scope)),
        _ => rust_type(t, scope),
    }
}

/// The wasm import name of a method, carrying its full signature, as the
/// registry names it: "count()->i64", "add(str,i64)->i64".
fn import_name(m: &Method) -> String {
    let params: Vec<&str> = m.params.iter().map(|p| p.ty.as_str()).collect();
    let mut out = format!("{}({})", m.name, params.join(","));
    if m.result != "void" {
        write!(out, "->{}", m.result).unwrap();
    }
    out
}

/// `a`, `b`, `c`
fn join(names: &[String]) -> String {
    names.iter().map(|n| format!("`{n}`")).collect::<Vec<_>>().join(", ")
}

// ---------------------------------------------------------------- code

fn generate(schemas: &[Schema]) -> Result<String, String> {
    // Every schema's records, once each (two libraries may use the same).
    let mut records: BTreeMap<String, Record> = BTreeMap::new();
    let mut record_order = Vec::new();
    for s in schemas {
        for r in &s.records {
            match records.get(&r.name) {
                Some(other) if other != r => {
                    return Err(format!("record {} is described with other fields in two schemas", r.name));
                }
                Some(_) => {}
                None => {
                    records.insert(r.name.clone(), r.clone());
                    record_order.push(r.name.clone());
                }
            }
        }
    }
    let ty = |text: &str| Ty::parse(text, &records);

    let mut out = String::from("// Generated by forge-sdk from the services' schemas (FORGE_SCHEMA). Do not edit.\n\n");
    let mut names: Vec<(String, String)> = Vec::new(); // Rust name, what it is
    let mut claim = |name: String, what: String| -> Result<(), String> {
        if let Some((_, other)) = names.iter().find(|(n, _)| *n == name) {
            return Err(format!("{other} and {what} would both be the Rust type {name}"));
        }
        names.push((name, what));
        Ok(())
    };

    // Records first, at the top (forge_sdk::services::<Name>).
    for rname in &record_order {
        let r = &records[rname];
        let name = record_name(&r.name);
        claim(name.clone(), format!("record {}", r.name))?;
        let (mut fields, mut encode, mut decode) = (String::new(), String::new(), String::new());
        for f in &r.fields {
            let n = ident(&f.name);
            let t = ty(&f.ty).map_err(|e| format!("record {}: field {}: {e}", r.name, f.name))?;
            writeln!(fields, "    pub {n}: {},", rust_type(&t, "")).unwrap();
            writeln!(encode, "        crate::codec::Encode::encode(&self.{n}, out);").unwrap();
            writeln!(decode, "            {n}: crate::codec::Decode::decode(r)?,").unwrap();
        }
        write!(
            out,
            "/// Record `{0}`.\n\
             #[derive(Debug, Clone, PartialEq, Default)]\n\
             #[allow(non_snake_case)]\n\
             pub struct {1} {{\n{2}}}\n\n\
             impl crate::codec::Encode for {1} {{\n    fn encode(&self, out: &mut Vec<u8>) {{\n{3}    }}\n}}\n\n\
             impl crate::codec::Decode for {1} {{\n\
             \x20   fn decode(r: &mut crate::codec::Reader<'_>) -> crate::Result<Self> {{\n\
             \x20       r.enter()?;\n\
             \x20       let v = {1} {{\n{4}        }};\n\
             \x20       r.leave();\n\
             \x20       Ok(v)\n\
             \x20   }}\n}}\n\n",
            r.name, name, fields, encode, decode
        )
        .unwrap();
    }

    // Events next, at the top too (forge_sdk::services::AppTick); once each.
    let mut seen_events: Vec<&str> = Vec::new();
    for e in schemas.iter().flat_map(|s| &s.events) {
        if seen_events.contains(&e.name.as_str()) {
            continue;
        }
        seen_events.push(&e.name);
        let name = event_name(&e.name);
        claim(name.clone(), format!("event {}", e.name))?;
        let (mut params, mut args_type, mut encode, mut doc_args) =
            (String::new(), String::new(), String::new(), String::new());
        for (i, p) in e.params.iter().enumerate() {
            let t = ty(&p.ty).map_err(|err| format!("event {}: {err}", e.name))?;
            let n = ident(&p.name);
            let sep = if i != 0 { ", " } else { "" };
            write!(params, "{sep}{n}: {}", borrowed_type(&t, "")).unwrap();
            write!(args_type, "{}, ", rust_type(&t, "")).unwrap();
            if t == Ty::Bytes {
                writeln!(encode, "        crate::codec::encode_bytes({n}, &mut __args);").unwrap();
            } else {
                writeln!(encode, "        crate::codec::Encode::encode(&{n}, &mut __args);").unwrap();
            }
            write!(doc_args, "{sep}{}: {}", p.name, p.ty).unwrap();
        }
        write!(
            out,
            "/// Event `{0}({4})` (library `{1}`): `{2}::on(Self::handler)` subscribes a\n\
             /// handler, `{2}::emit(...)` emits one.\n\
             #[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]\n\
             pub struct {2};\n\n\
             impl crate::Event for {2} {{\n\
             \x20   const NAME: &'static str = \"{0}\";\n\
             \x20   type Args = ({3});\n\
             }}\n\n\
             impl {2} {{\n\
             \x20   /// Emits it: delivered to its subscribers at the host's next pump.\n\
             \x20   #[allow(dead_code, clippy::all)]\n\
             \x20   pub fn emit({5}) -> crate::Result<()> {{\n\
             \x20       #[allow(unused_mut)]\n\
             \x20       let mut __args = Vec::new();\n\
             {6}\
             \x20       crate::emit_encoded(\"{0}\", &__args)\n\
             \x20   }}\n\
             }}\n\n",
            e.name, e.library, name, args_type, doc_args, params, encode
        )
        .unwrap();
    }

    // Services: a module each.
    let mut seen_services: Vec<&str> = Vec::new();
    for s in schemas.iter().flat_map(|s| &s.services) {
        if seen_services.contains(&s.name.as_str()) {
            return Err(format!("service {} is in two schemas", s.name));
        }
        seen_services.push(&s.name);
        let mut methods = String::new();
        for m in &s.methods {
            method(&mut methods, s, m, &ty).map_err(|e| format!("{}.{}: {e}", s.name, m.name))?;
        }
        write!(
            out,
            "/// Service `{}` (library `{}`).\n\
             pub mod {} {{\n    #![allow(unused_imports, clippy::all)]\n    use crate::__private::*;\n\n{}}}\n\n",
            s.name,
            s.library,
            ident(&s.name),
            methods
        )
        .unwrap();
    }
    Ok(out)
}

fn method(
    out: &mut String,
    service: &Service,
    m: &Method,
    ty: &dyn Fn(&str) -> Result<Ty, String>,
) -> Result<(), String> {
    let (mut params, mut raw_params, mut prelude, mut call_args) =
        (String::new(), String::new(), String::new(), String::new());
    for (i, p) in m.params.iter().enumerate() {
        let t = ty(&p.ty)?;
        // Parameters are prefixed in the raw declaration so that they never
        // collide with the generated locals (__out).
        let n = ident(&p.name);
        let raw = format!("p{i}");
        let sep = if raw_params.is_empty() { "" } else { ", " };
        let psep = if i != 0 { ", " } else { "" };
        if t.encoded() {
            // Encoded into a buffer, passed as (ptr, len).
            if t == Ty::Bytes {
                write!(
                    prelude,
                    "        let mut __{raw} = Vec::new();\n        crate::codec::encode_bytes({n}, &mut __{raw});\n"
                )
                .unwrap();
            } else {
                writeln!(prelude, "        let __{raw} = crate::codec::encode({n});").unwrap();
            }
            write!(params, "{psep}{n}: {}", borrowed_type(&t, "super::")).unwrap();
            write!(raw_params, "{sep}{raw}_ptr: *const u8, {raw}_len: usize").unwrap();
            write!(call_args, "__{raw}.as_ptr(), __{raw}.len(), ").unwrap();
            continue;
        }
        match t {
            Ty::Str => {
                write!(params, "{psep}{n}: &str").unwrap();
                write!(raw_params, "{sep}{raw}_ptr: *const u8, {raw}_len: usize").unwrap();
                write!(call_args, "{n}.as_ptr(), {n}.len(), ").unwrap();
            }
            Ty::Args => {
                write!(params, "{psep}{n}: impl Args").unwrap();
                write!(raw_params, "{sep}{raw}_ptr: *const RawValue, {raw}_len: usize").unwrap();
                writeln!(prelude, "        let __args = {n}.to_raw_args();").unwrap();
                call_args += "__args.as_ptr(), __args.len(), ";
            }
            Ty::Bool => {
                write!(params, "{psep}{n}: bool").unwrap();
                write!(raw_params, "{sep}{raw}: i32").unwrap();
                write!(call_args, "{n} as i32, ").unwrap();
            }
            Ty::I32 | Ty::I64 | Ty::F64 => {
                let r = rust_type(&t, "");
                write!(params, "{psep}{n}: {r}").unwrap();
                write!(raw_params, "{sep}{raw}: {r}").unwrap();
                write!(call_args, "{n}, ").unwrap();
            }
            _ => return Err(format!("parameter {} cannot be {}", p.name, p.ty)),
        }
    }

    let result = ty(&m.result)?;
    let name = ident(&m.name);
    let raw_name = format!("raw_{}", m.name);
    let has_result = result != Ty::Void;
    let raw_result = match &result {
        t if t.encoded() => "[u32; 2]".to_string(),
        Ty::Str => "[u32; 2]".into(),
        Ty::Bool => "i32".into(),
        Ty::I32 => "i32".into(),
        Ty::I64 => "i64".into(),
        Ty::F64 => "f64".into(),
        _ => String::new(),
    };
    let rust_result = match &result {
        t if t.encoded() => rust_type(t, "super::"),
        Ty::Void => "()".into(),
        t => rust_type(t, ""),
    };

    if has_result {
        write!(raw_params, "{}out: *mut {raw_result}", if raw_params.is_empty() { "" } else { ", " }).unwrap();
        call_args += "&mut __out";
    } else if call_args.ends_with(", ") {
        call_args.truncate(call_args.len() - 2);
    }

    let import = import_name(m);
    write!(
        out,
        "    #[link(wasm_import_module = \"{}\")]\n    unsafe extern \"C\" {{\n        #[link_name = \"{import}\"]\n        fn {raw_name}({raw_params}) -> u64;\n    }}\n\n",
        service.name
    )
    .unwrap();

    let body = if !has_result {
        format!("unsafe {{ check({raw_name}({call_args})) }}")
    } else {
        let convert = match &result {
            t if t.encoded() => "unsafe { take_decoded(__out) }",
            Ty::Str => "Ok(unsafe { take_string(__out) })",
            Ty::Bool => "Ok(__out != 0)",
            _ => "Ok(__out)",
        };
        format!(
            "let mut __out: {raw_result} = Default::default();\n        unsafe {{ check({raw_name}({call_args}))? }};\n        {convert}"
        )
    };
    let mut doc = format!("    /// `{}.{import}`", service.name);
    if m.worker_only {
        doc += " (workers only: it blocks, call it from a task)";
    } else if m.any_thread {
        doc += " (callable from workers)";
    }
    if !m.permissions.is_empty() {
        write!(
            doc,
            "\n    ///\n    /// Needs permission{} {} (in the manifest, and granted):\n    /// `Error::Denied` otherwise.",
            if m.permissions.len() == 1 { "" } else { "s" },
            join(&m.permissions)
        )
        .unwrap();
    }
    write!(out, "{doc}\n    pub fn {name}({params}) -> Result<{rust_result}> {{\n{prelude}        {body}\n    }}\n\n")
        .unwrap();
    Ok(())
}

// ---------------------------------------------------------------- tests
// rustc --edition 2024 --test build.rs (forge's CTest runs them: forge-sdk.build).

#[cfg(test)]
mod tests {
    use super::*;

    fn code(json: &str) -> Result<String, String> {
        generate(&[Schema::from_json(&Json::parse(json)?)?])
    }

    fn method(name: &str, params: &[(&str, &str)], result: &str) -> String {
        let params: Vec<String> = params.iter().map(|(n, t)| format!(r#"{{"name":"{n}","type":"{t}"}}"#)).collect();
        format!(
            r#"{{"name":"{name}","params":[{}],"result":"{result}","any_thread":false,"worker_only":false,"permissions":[]}}"#,
            params.join(",")
        )
    }

    fn schema(records: &str, services: &[(&str, Vec<String>)], events: &str) -> String {
        let services: Vec<String> = services
            .iter()
            .map(|(n, m)| format!(r#"{{"name":"{n}","library":"app","methods":[{}]}}"#, m.join(",")))
            .collect();
        format!(
            r#"{{"version":5,"forge":"0.1.0","records":[{records}],"services":[{}],"events":[{events}],"permissions":[]}}"#,
            services.join(",")
        )
    }

    #[test]
    fn services() {
        let rs = code(&schema(
            "",
            &[(
                "counter",
                vec![
                    method("bump", &[("by", "i64")], "i64"),
                    method("name", &[], "str"),
                    method("log", &[("args", "args")], "void"),
                    method("type", &[("self", "bool")], "bool"),
                ],
            )],
            "",
        ))
        .unwrap();
        assert!(rs.contains("pub mod counter {"));
        assert!(rs.contains("#[link(wasm_import_module = \"counter\")]"));
        assert!(rs.contains("#[link_name = \"bump(i64)->i64\"]"));
        assert!(rs.contains("pub fn bump(by: i64) -> Result<i64>"));
        assert!(rs.contains("pub fn name() -> Result<String>"));
        assert!(rs.contains("pub fn log(args: impl Args) -> Result<()>"));
        // Keywords: raw identifiers, or renamed when they cannot be raw.
        assert!(rs.contains("pub fn r#type(self_: bool) -> Result<bool>"));
    }

    #[test]
    fn structured_types() {
        let rs = code(&schema(
            r#"{"name":"pin","fields":[{"name":"lat","type":"f64"},{"name":"label","type":"option<str>"}]}"#,
            &[("pins", vec![method("near", &[("key", "bytes")], "list<option<pin>>")])],
            "",
        ))
        .unwrap();
        assert!(rs.contains("pub struct Pin {\n    pub lat: f64,\n    pub label: Option<String>,\n}"));
        assert!(rs.contains("impl crate::codec::Decode for Pin {"));
        assert!(rs.contains(
            "#[link_name = \"near(bytes)->list<option<pin>>\"]\n        fn raw_near(p0_ptr: *const u8, p0_len: usize, out: *mut [u32; 2]) -> u64;"
        ));
        assert!(rs.contains(
            "pub fn near(key: &[u8]) -> Result<Vec<Option<super::Pin>>> {\n        let mut __p0 = Vec::new();\n        crate::codec::encode_bytes(key, &mut __p0);\n"
        ));
    }

    #[test]
    fn name_clashes() {
        let records =
            r#"{"name":"a_b","fields":[{"name":"x","type":"i32"}]},{"name":"aB","fields":[{"name":"x","type":"i32"}]}"#;
        assert_eq!(
            code(&schema(records, &[], "")).unwrap_err(),
            "record a_b and record aB would both be the Rust type AB"
        );
        let record = r#"{"name":"app_moved","fields":[{"name":"x","type":"i32"}]}"#;
        let event = r#"{"name":"app.moved","library":"app","params":[],"permissions":[]}"#;
        assert_eq!(
            code(&schema(record, &[], event)).unwrap_err(),
            "record app_moved and event app.moved would both be the Rust type AppMoved"
        );
    }

    #[test]
    fn events() {
        let rs = code(&schema(
            r#"{"name":"spot","fields":[{"name":"x","type":"i32"},{"name":"y","type":"i32"}]}"#,
            &[],
            r#"{"name":"app.player_joined","library":"app","params":[{"name":"id","type":"i64"},{"name":"name","type":"str"}],"permissions":[]},
               {"name":"app.moved","library":"app","params":[{"name":"path","type":"list<spot>"},{"name":"end","type":"option<bool>"}],"permissions":[]},
               {"name":"quit","library":"app","params":[],"permissions":[]}"#,
        ))
        .unwrap();
        assert!(rs.contains(
            "pub struct AppPlayerJoined;\n\nimpl crate::Event for AppPlayerJoined {\n    const NAME: &'static str = \"app.player_joined\";\n    type Args = (i64, String, );\n"
        ));
        assert!(rs.contains("pub fn emit(id: i64, name: &str) -> crate::Result<()> {"));
        assert!(rs.contains("type Args = (Vec<Spot>, Option<bool>, );"));
        assert!(rs.contains("pub fn emit(path: &[Spot], end: &Option<bool>) -> crate::Result<()> {"));
        assert!(rs.contains("        crate::codec::Encode::encode(&path, &mut __args);\n"));
        assert!(rs.contains("pub struct Quit;"));
        assert!(rs.contains("type Args = ();"));
        assert!(rs.contains("pub fn emit() -> crate::Result<()> {"));
    }

    #[test]
    fn schemas_merge_and_refuse() {
        let one = schema(r#"{"name":"p","fields":[{"name":"x","type":"i32"}]}"#, &[("a", vec![])], "");
        let two = schema(r#"{"name":"p","fields":[{"name":"x","type":"i32"}]}"#, &[("b", vec![])], "");
        let parsed: Vec<Schema> =
            [one.as_str(), two.as_str()].iter().map(|j| Schema::from_json(&Json::parse(j).unwrap()).unwrap()).collect();
        let rs = generate(&parsed).unwrap();
        assert_eq!(rs.matches("pub struct P {").count(), 1);
        assert!(rs.contains("pub mod a {") && rs.contains("pub mod b {"));
        // Another record of the same name, a service twice, a newer schema, an unknown type.
        let other = schema(r#"{"name":"p","fields":[{"name":"y","type":"i32"}]}"#, &[], "");
        let parsed: Vec<Schema> = [one.as_str(), other.as_str()]
            .iter()
            .map(|j| Schema::from_json(&Json::parse(j).unwrap()).unwrap())
            .collect();
        assert!(generate(&parsed).unwrap_err().contains("other fields"));
        let parsed: Vec<Schema> =
            [one.as_str(), one.as_str()].iter().map(|j| Schema::from_json(&Json::parse(j).unwrap()).unwrap()).collect();
        assert!(generate(&parsed).unwrap_err().contains("service a is in two schemas"));
        assert!(
            Schema::from_json(&Json::parse(r#"{"version":99}"#).unwrap()).unwrap_err().contains("update forge-sdk")
        );
        assert!(
            code(&schema("", &[("s", vec![method("f", &[("x", "nope")], "void")])], ""))
                .unwrap_err()
                .contains("unknown type 'nope'")
        );
    }

    #[test]
    fn json() {
        let v = Json::parse(r#" {"a": [1, -2.5e1, true, null, "x\"é😀\n"]} "#).unwrap();
        assert_eq!(
            v.get("a"),
            Some(&Json::Array(vec![
                Json::Number(1.0),
                Json::Number(-25.0),
                Json::Bool(true),
                Json::Null,
                Json::String("x\"é😀\n".into())
            ]))
        );
        for bad in ["", "{", "[1,]", r#"{"a" 1}"#, r#""\ud800""#, "1 2", r#""a"#] {
            assert!(Json::parse(bad).is_err(), "{bad}");
        }
    }
}
