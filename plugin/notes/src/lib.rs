//! Uses services from two libraries: `logger` (log) and `kv` + `counter` (store).
use forge_sdk::prelude::*;
use forge_sdk::services::{counter, kv, logger};

#[derive(Default)]
struct NotesPlugin;

impl Plugin for NotesPlugin {
    fn on_load(&mut self) -> Result<()> {
        kv::set("owner", "notes")?;
        logger::log(("ready, store holds ", kv::size()?, " key(s)"))
    }

    fn on_call(&mut self) -> Result<()> {
        let n = counter::increment("notes.calls", 1)?;
        let key = format!("note:{n}");
        kv::set(&key, &format!("note number {n}"))?;
        logger::log(("saved ", key.as_str(), " = '", kv::get(&key)?, "'"))
    }

    fn on_unload(&mut self) -> Result<()> {
        // A C++ exception in the library is an ordinary Rust error here.
        if let Err(e) = kv::get("missing") {
            logger::log(("handled error: ", e.to_string()))?;
        }
        let erased = kv::erase("note:1")?;
        logger::log((
            "calls: ", counter::value("notes.calls")?,
            ", erased note:1: ", erased,
            ", keys left: ", kv::size()?,
        ))
    }
}

export_plugin!(NotesPlugin);
