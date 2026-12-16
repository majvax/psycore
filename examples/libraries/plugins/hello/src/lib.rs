//! Uses the `logger` service of the log library (C++26 reflection, spdlog).
use forge_sdk::prelude::*;
use forge_sdk::services::logger;

#[derive(Default)]
struct Hello {
    index: i32,
}

impl Plugin for Hello {
    fn on_load(&mut self) -> Result<()> {
        subscribe("app.call")?;
        logger::log(("loaded, logger prefix is '", logger::prefix()?, "'"))
    }

    fn on_event(&mut self, event: &Event) -> Result<i32> {
        if event.is("app.call") {
            self.index += 1;
            logger::log(("call ", self.index, ", half: ", self.index as f64 / 2.0, ", even: ", self.index % 2 == 0))?;
        }
        Ok(0)
    }

    fn on_unload(&mut self) -> Result<()> {
        // The logger is shared: this counts the lines of every plugin.
        logger::log(("unloading, logger printed ", logger::count()?, " lines"))
    }
}

export_plugin!(Hello);
