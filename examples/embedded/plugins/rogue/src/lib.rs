//! A misbehaving plugin, to show what the sandbox does with it: it tries to
//! grab a lot of memory, then hangs. The host logs it and carries on.
use forge_sdk::prelude::*;
use forge_sdk::services::{AppTick, console};

#[derive(Default)]
struct Rogue;

#[plugin]
impl Rogue {
    #[on(AppTick)]
    fn tick(&mut self, tick: i64) -> Result<()> {
        if tick == 1 {
            console::print("going into an endless loop")?;
            // Interrupted after Config::limits.call_timeout.
            let mut n: u64 = 0;
            loop {
                n = std::hint::black_box(n.wrapping_add(1));
            }
        }
        Ok(())
    }
}

impl Plugin for Rogue {
    fn on_load(&mut self) -> Result<()> {
        // More than its memory limit (4 MiB, from its forge.toml): memory.grow fails, the
        // allocation aborts, and this hook traps (its handler is subscribed
        // already).
        let hog = vec![1u8; 256 << 20];
        console::print(("allocated ", hog.len() as i64, " bytes?!"))
    }
}
