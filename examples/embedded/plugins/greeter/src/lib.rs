//! Welcomes players: keeps score through the host's services, shouts their
//! name on a worker thread, and tells the host when it is done.
use forge_sdk::prelude::*;
use forge_sdk::services::{Entry, console, scores, text};

#[derive(Default)]
struct Greeter {
    ticks: i64,
}

impl Plugin for Greeter {
    fn on_load(&mut self) -> Result<()> {
        subscribe("app.player_joined")?;
        subscribe("app.tick")?;
        console::print("ready")
    }

    fn on_event(&mut self, event: &Event) -> Result<i32> {
        if event.is("app.player_joined") {
            let player = event.str(0).ok_or("app.player_joined: no player")?;
            let score = scores::add(player, 10)?;
            console::print(("welcome ", player, ", you have ", score, " points"))?;
            // The host's errors are ordinary Rust errors.
            if let Err(e) = scores::add(player, -1) {
                console::print(("refused as expected (code ", e.code, "): ", e.message))?;
            }
            spawn("shout", player)?;
        } else if event.is("app.tick") {
            self.ticks += 1;
            if self.ticks == 3 {
                console::print(("leader after 3 ticks: ", scores::leader()?))?;
                // Records and lists: a Vec<Entry> comes back, and goes over again.
                let table: Vec<Entry> = scores::table()?;
                for Entry { player, score } in &table {
                    console::print(("  ", player.as_str(), ": ", *score))?;
                }
                if scores::matches(&table)? {
                    emit("greeter.ranked", &(table.len() as i64,));
                }
            }
        } else if let Some(done) = event.worker() {
            let player = match done.result {
                Ok(shouted) => shouted.to_lowercase(),
                Err(e) => return Err(Error::new(format!("worker {} failed: {e}", done.task))),
            };
            console::print(("worker ", done.task as i64, " shouted ", player.to_uppercase()))?;
            emit("greeter.welcomed", &(player.as_str(), scores::get(&player)?));
        }
        Ok(0)
    }

    // On a worker thread, in a separate instance: only services marked
    // any_thread are callable here (scores::add would be refused).
    fn worker(job: &str, input: String) -> Result<String> {
        match job {
            "shout" => text::upper(&input),
            _ => Err(Error::new(format!("unknown job {job}"))),
        }
    }

    fn on_unload(&mut self) -> Result<()> {
        console::print(("bye after ", self.ticks, " ticks"))
    }
}

export_plugin!(Greeter);
