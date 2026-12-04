use forge_sdk::prelude::*;
use forge_sdk::services::logger;

#[derive(Default)]
struct TestPlugin {
    index: i32,
}

impl Plugin for TestPlugin {
    fn on_load(&mut self) -> Result<()> {
        logger::log(("loaded, logger prefix is '", logger::prefix()?, "'"))
    }

    fn on_call(&mut self) -> Result<()> {
        self.index += 1;
        logger::log(("call ", self.index, ", half: ", self.index as f64 / 2.0, ", even: ", self.index % 2 == 0))
    }

    fn on_unload(&mut self) -> Result<()> {
        // The logger is shared: this counts the lines of every plugin.
        logger::log(("unloading, logger printed ", logger::count()?, " lines"))
    }
}

export_plugin!(TestPlugin);
