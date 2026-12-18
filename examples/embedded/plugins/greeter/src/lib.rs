//! Welcomes players: keeps score through the host's services, shouts their
//! name on a worker thread, and tells the host when it is done.
use forge_sdk::prelude::*;
use forge_sdk::services::{AppPlayerJoined, AppTick, Entry, console, scores, text};

// The greeter's own events, as its forge.toml declares them.
forge_sdk::event! {
    /// A player was welcomed, with their score.
    pub GreeterWelcomed = "greeter.welcomed"(player: String, score: i64)
}
forge_sdk::event! {
    /// The greeter read the scoreboard.
    pub GreeterRanked = "greeter.ranked"(players: i64)
}

#[derive(Default)]
struct Greeter {
    ticks: i64,
}

/// On a worker thread, in a separate instance: only services marked
/// any_thread are callable here (scores::add would be refused).
#[task]
fn shout(player: String) -> Result<String> {
    text::upper(&player)
}

#[plugin]
impl Greeter {
    #[on(AppPlayerJoined)]
    fn joined(&mut self, player: String) -> Result<()> {
        let score = scores::add(&player, 10)?;
        console::print(("welcome ", player.as_str(), ", you have ", score, " points"))?;
        // The host's errors are ordinary Rust errors.
        if let Err(e) = scores::add(&player, -1) {
            console::print(("refused as expected (code ", e.code, "): ", e.message))?;
        }
        let task = shout::spawn(player.clone())?;
        let id = task.id() as i64;
        task.then(move |_: &mut Greeter, shouted: Result<String>| {
            let shouted = shouted.map_err(|e| Error::new(format!("task {id} failed: {e}")))?;
            console::print(("task ", id, " shouted ", shouted.as_str()))?;
            GreeterWelcomed::emit(&player, scores::get(&player)?)
        })
    }

    #[on(AppTick)]
    fn tick(&mut self, _tick: i64) -> Result<()> {
        self.ticks += 1;
        if self.ticks == 3 {
            console::print(("leader after 3 ticks: ", scores::leader()?))?;
            // Records and lists: a Vec<Entry> comes back, and goes over again.
            let table: Vec<Entry> = scores::table()?;
            for Entry { player, score } in &table {
                console::print(("  ", player.as_str(), ": ", *score))?;
            }
            if scores::matches(&table)? {
                GreeterRanked::emit(table.len() as i64)?;
            }
        }
        Ok(())
    }
}

impl Plugin for Greeter {
    fn on_load(&mut self) -> Result<()> {
        console::print("ready")
    }

    fn on_unload(&mut self) -> Result<()> {
        console::print(("bye after ", self.ticks, " ticks"))
    }
}
