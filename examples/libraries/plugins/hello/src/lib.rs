//! Uses the `logger` service of the log library (C++26 reflection, spdlog).
use forge_sdk::prelude::*;
use forge_sdk::services::{AppCall, logger};

#[derive(Default)]
struct Hello {
    calls: i32,
}

#[plugin]
impl Hello {
    #[on(AppCall)]
    fn call(&mut self, index: i32) -> Result<()> {
        self.calls += 1;
        logger::log(("call ", index, ", half: ", index as f64 / 2.0, ", even: ", index % 2 == 0))
    }
}

impl Plugin for Hello {
    fn on_load(&mut self) -> Result<()> {
        logger::log(("loaded, logger prefix is '", logger::prefix()?, "'"))
    }

    fn on_unload(&mut self) -> Result<()> {
        // The logger is shared: this counts the lines of every plugin.
        logger::log(("unloading after ", self.calls, " calls, logger printed ", logger::count()?, " lines"))
    }
}
