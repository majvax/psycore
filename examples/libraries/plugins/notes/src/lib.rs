//! Uses services from two libraries: `logger` (log) and `kv` + `counter` (store).
use forge_sdk::prelude::*;
use forge_sdk::services::{counter, kv, logger};

#[derive(Default)]
struct Notes;

impl Plugin for Notes {
    fn on_load(&mut self) -> Result<()> {
        subscribe("app.call")?;
        kv::set("owner", "notes")?;
        logger::log(("ready, store holds ", kv::size()?, " key(s)"))
    }

    fn on_event(&mut self, event: &Event) -> Result<i32> {
        if event.is("app.call") {
            let n = counter::increment("notes.calls", 1)?;
            let key = format!("note:{n}");
            kv::set(&key, &format!("note number {n}"))?;
            logger::log(("saved ", key.as_str(), " = '", kv::get(&key)?, "'"))?;
        }
        Ok(0)
    }

    fn on_unload(&mut self) -> Result<()> {
        // A C++ exception in the library is an ordinary Rust error here.
        if let Err(e) = kv::get("missing") {
            logger::log(("handled error: ", e.to_string()))?;
        }
        let erased = kv::erase("note:1")?;
        logger::log((
            "calls: ",
            counter::value("notes.calls")?,
            ", erased note:1: ",
            erased,
            ", keys left: ",
            kv::size()?,
        ))
    }
}

export_plugin!(Notes);
