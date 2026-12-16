//! A misbehaving plugin, to show what the sandbox does with it: it tries to
//! grab a lot of memory, then hangs. The host logs it and carries on.
use forge_sdk::prelude::*;
use forge_sdk::services::console;

#[derive(Default)]
struct Rogue;

impl Plugin for Rogue {
    fn on_load(&mut self) -> Result<()> {
        subscribe("app.tick")?;
        // More than Config::limits.max_memory_bytes: memory.grow fails, the
        // allocation aborts, and this hook traps.
        let hog = vec![1u8; 256 << 20];
        console::print(("allocated ", hog.len() as i64, " bytes?!"))
    }

    fn on_event(&mut self, event: &Event) -> Result<i32> {
        if event.is("app.tick") && event.i64(0) == Some(1) {
            console::print("going into an endless loop")?;
            // Interrupted after Config::limits.call_timeout.
            let mut n: u64 = 0;
            loop {
                n = std::hint::black_box(n.wrapping_add(1));
            }
        }
        Ok(0)
    }
}

export_plugin!(Rogue);
