//! Forge plugin SDK: write sandboxed WASM plugins that use services provided
//! by a host application (or by native libraries it loads).
//!
//! Services and events are generated from the schemas of the host's services
//! (`<name>.forge.json`, listed in `FORGE_SCHEMA`: see docs/bindings.md), so a wrong
//! call, a wrong event handler or a wrong emit is a Rust compile error, and a
//! plugin built against other services is refused when it is loaded:
//!
//! ```ignore
//! use forge_sdk::prelude::*;
//! use forge_sdk::services::{AppTick, MyStatus, kv};
//!
//! #[derive(Default)]
//! struct MyPlugin;
//!
//! #[plugin]
//! impl MyPlugin {
//!     // A handler: the plugin, then the event's arguments, typed.
//!     #[on(AppTick)]
//!     fn tick(&mut self, _dt: i64) -> Result<()> {
//!         MyStatus::emit("keys", kv::size()?)
//!     }
//! }
//!
//! impl Plugin for MyPlugin {
//!     fn on_load(&mut self) -> Result<()> {
//!         kv::set("greeting", "hello")
//!     }
//! }
//! ```
//!
//! Work in parallel goes to tasks: functions marked [`task`] run on a worker
//! thread, in another instance of the plugin (its own memory: only their
//! arguments go over), and their result comes back to a continuation:
//!
//! ```ignore
//! #[task]
//! fn shout(text: String) -> Result<String> {
//!     services::text::upper(&text)
//! }
//!
//! shout::spawn(name)?.then(|me: &mut MyPlugin, shouted: Result<String>| { ... })?;
//! ```
//!
//! The attributes only generate calls to the typed API below: without them,
//! subscribe with `AppTick::on(Self::tick)` in `on_load`, and export the
//! plugin with [`export_plugin!`].

#![warn(missing_docs)]

use std::fmt;

/// One module per service, one function per method, generated from the host's
/// services' schemas (see `FORGE_SCHEMA` in this crate's build script).
#[allow(missing_docs)]
pub mod services {
    include!(concat!(env!("OUT_DIR"), "/services.rs"));
}

// ------------------------------------------------------------------ errors

/// An error from a service call, or one a plugin reports to the host: a code
/// (see [`code`]) and a message.
///
/// ```ignore
/// match users::get(7) {
///     Err(e) if e.code == code::NOT_FOUND => { /* ... */ }
///     r => { r?; }
/// }
/// ```
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Error {
    /// What kind of failure: one of [`code`], or a service's own (from
    /// [`code::USER`] up).
    pub code: i32,
    /// What happened.
    pub message: String,
}

/// Error codes ([`Error::code`]): `FORGE_ERROR_*` in the host's C ABI.
pub mod code {
    /// The service failed (an exception...).
    pub const FAILED: i32 = 1;
    /// The plugin may not do this.
    pub const DENIED: i32 = 2;
    /// The call doesn't fit the method.
    pub const INVALID_ARGUMENT: i32 = 3;
    /// What was asked for doesn't exist.
    pub const NOT_FOUND: i32 = 4;
    /// The first code of a service's own.
    pub const USER: i32 = 1000;
}

impl Error {
    /// A failure ([`code::FAILED`]) with this message.
    pub fn new(message: impl Into<String>) -> Self {
        Error { code: code::FAILED, message: message.into() }
    }

    /// An error with this code and message.
    pub fn with_code(code: i32, message: impl Into<String>) -> Self {
        Error { code, message: message.into() }
    }
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(&self.message)
    }
}

impl std::error::Error for Error {}

impl From<&str> for Error {
    fn from(s: &str) -> Self {
        Error::new(s)
    }
}

impl From<String> for Error {
    fn from(s: String) -> Self {
        Error::new(s)
    }
}

/// `Result` with [`Error`].
pub type Result<T> = std::result::Result<T, Error>;

// ------------------------------------------------------------------ variadic arguments

/// One variadic argument as the host reads it. Types match `forge/abi.h`.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct RawValue {
    ty: u32,
    bits: u64,
}

/// A type that can be passed as a variadic argument (or an event argument).
pub trait IntoValue {
    /// Its raw form; strings are borrowed, not copied.
    fn to_raw(&self) -> RawValue;
}

impl IntoValue for i32 {
    fn to_raw(&self) -> RawValue {
        RawValue { ty: 1, bits: *self as u32 as u64 }
    }
}
impl IntoValue for i64 {
    fn to_raw(&self) -> RawValue {
        RawValue { ty: 2, bits: *self as u64 }
    }
}
impl IntoValue for f64 {
    fn to_raw(&self) -> RawValue {
        RawValue { ty: 3, bits: self.to_bits() }
    }
}
impl IntoValue for bool {
    fn to_raw(&self) -> RawValue {
        RawValue { ty: 4, bits: *self as u64 }
    }
}
impl IntoValue for str {
    fn to_raw(&self) -> RawValue {
        RawValue { ty: 5, bits: self.as_ptr() as u32 as u64 | (self.len() as u64) << 32 }
    }
}
impl IntoValue for String {
    fn to_raw(&self) -> RawValue {
        self.as_str().to_raw()
    }
}
impl<T: IntoValue + ?Sized> IntoValue for &T {
    fn to_raw(&self) -> RawValue {
        (**self).to_raw()
    }
}

/// Arguments of a variadic method: a single value or a tuple of values.
/// Borrowed strings are passed without copying.
pub trait Args {
    /// The values, in order.
    fn to_raw_args(&self) -> Vec<RawValue>;
}

impl<T: IntoValue> Args for T {
    fn to_raw_args(&self) -> Vec<RawValue> {
        vec![IntoValue::to_raw(self)]
    }
}
impl Args for () {
    fn to_raw_args(&self) -> Vec<RawValue> {
        Vec::new()
    }
}

macro_rules! tuple_args {
    ($($name:ident)+) => {
        impl<$($name: IntoValue),+> Args for ($($name,)+) {
            #[allow(non_snake_case)]
            fn to_raw_args(&self) -> Vec<RawValue> {
                let ($($name,)+) = self;
                vec![$(IntoValue::to_raw($name)),+]
            }
        }
    };
}
tuple_args!(A);
tuple_args!(A B);
tuple_args!(A B C);
tuple_args!(A B C D);
tuple_args!(A B C D E);
tuple_args!(A B C D E F);
tuple_args!(A B C D E F G);
tuple_args!(A B C D E F G H);
tuple_args!(A B C D E F G H I);
tuple_args!(A B C D E F G H I J);
tuple_args!(A B C D E F G H I J K);
tuple_args!(A B C D E F G H I J K L);

// ------------------------------------------------------------------ events

/// A declared event: generated for each event of the host and its libraries
/// (a unit struct, named after the event: `app.tick` is `AppTick`), with an
/// `emit` function taking its arguments.
pub trait Event: 'static {
    /// Its name.
    const NAME: &'static str;
    /// Its arguments, as a tuple of owned values.
    type Args: codec::Decode + 'static;

    /// Subscribes `handler`: from now on it gets every `Self` event, with the
    /// plugin and the event's arguments: `fn tick(&mut self, dt: i64) ->
    /// Result<()>` (or `Result<bool>`, `Result<i32>`: whether it handled it;
    /// the next subscribers don't get a sent event it handled).
    fn on<P: Plugin, H: Handler<P, Self::Args>>(handler: H) -> Result<Subscription> {
        __private::subscribe::<P, Self, H>(handler)
    }
}

/// An event handler: a function (or closure) of the plugin and of the
/// event's arguments, returning `Result<()>`, `Result<bool>` or `Result<i32>`.
pub trait Handler<P, Args>: 'static {
    /// Calls it.
    fn call(&mut self, plugin: &mut P, args: Args) -> Result<i32>;
}

/// What a handler returns: whether it handled the event.
pub trait Handled {
    /// Non-zero: handled.
    fn handled(self) -> i32;
}
impl Handled for () {
    fn handled(self) -> i32 {
        0
    }
}
impl Handled for bool {
    fn handled(self) -> i32 {
        self as i32
    }
}
impl Handled for i32 {
    fn handled(self) -> i32 {
        self
    }
}

macro_rules! handlers {
    ($($a:ident)*) => {
        impl<P, Func, R, $($a),*> Handler<P, ($($a,)*)> for Func
        where
            Func: FnMut(&mut P, $($a),*) -> Result<R> + 'static,
            R: Handled,
        {
            #[allow(non_snake_case)]
            fn call(&mut self, plugin: &mut P, ($($a,)*): ($($a,)*)) -> Result<i32> {
                Ok(self(plugin, $($a),*)?.handled())
            }
        }
    };
}
handlers!();
handlers!(A);
handlers!(A B);
handlers!(A B C);
handlers!(A B C D);
handlers!(A B C D E);
handlers!(A B C D E F);
handlers!(A B C D E F G);
handlers!(A B C D E F G H);

/// A handler subscribed with [`Event::on`]. Dropping it keeps the handler;
/// [`Subscription::cancel`] removes it.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Subscription {
    id: i32,
    handler: i32,
}

impl Subscription {
    /// No more events to this handler. An event costs nothing to the plugins
    /// not subscribed to it: cancel frequent ones while they are not needed.
    pub fn cancel(self) {
        unsafe { __private::sys::unsubscribe(self.id) };
        __private::handlers::remove(self.handler);
    }
}

// ------------------------------------------------------------------ permissions

/// Permissions (docs/permissions.md): those the plugin's manifest lists, and
/// which of them it holds. A method needing one it doesn't hold fails with
/// [`code::DENIED`].
///
/// ```ignore
/// if !permissions::has("user.write") {
///     permissions::request("user.write")?.then(|me: &mut MyPlugin, granted| {
///         if granted { me.sync() } else { Ok(()) }
///     });
/// }
/// ```
pub mod permissions {
    use crate::{__private, Error, Plugin, Result};

    /// Whether the plugin holds permission `name` now (`"user.write"`).
    pub fn has(name: &str) -> bool {
        unsafe { __private::sys::permission(name.as_ptr(), name.len()) == 1 }
    }

    /// Asks the host for permission `name`, which the manifest lists (usually
    /// an optional one). The answer comes to [`Request::then`] on a later
    /// pump: at once if it is held already. [`code::NOT_FOUND`](crate::code::NOT_FOUND)
    /// for an unknown permission, [`code::DENIED`](crate::code::DENIED) for
    /// one the manifest doesn't list.
    pub fn request(name: &str) -> Result<Request> {
        let handler = __private::handlers::add(Some(Box::new(|_, _| 0)), true);
        let status = unsafe { __private::sys::request(name.as_ptr(), name.len(), handler) };
        if let Err(e) = unsafe { __private::check(status) } {
            __private::handlers::remove(handler);
            return Err::<Request, Error>(e);
        }
        Ok(Request { handler })
    }

    /// A permission request, answered later.
    pub struct Request {
        handler: i32,
    }

    impl Request {
        /// Calls `then(plugin, granted)` with the host's answer.
        pub fn then<P: Plugin, F>(self, then: F)
        where
            F: FnOnce(&mut P, bool) -> Result<()> + 'static,
        {
            __private::handlers::answer_with::<P, F>(self.handler, then);
        }
    }
}

// ------------------------------------------------------------------ tasks

/// A function that runs on a worker thread: declare one with [`task`],
/// start it with its `spawn` (or [`spawn`]).
pub trait Task: 'static {
    /// Its name (the function's).
    const NAME: &'static str;
    /// Its arguments, as a tuple.
    type Args: codec::Encode + codec::Decode;
    /// What it returns.
    type Output: codec::Encode + codec::Decode + 'static;
    /// Runs it, on a worker: in an instance of its own (no plugin state), and
    /// only services callable from any thread.
    fn run(args: Self::Args) -> Result<Self::Output>;
}

pub use forge_sdk_macros::{on, plugin, task};

/// Runs task `T` on a worker thread, with `args`. Its result goes to the
/// continuation given to [`Pending::then`] (if it fails without one, the
/// host logs it).
pub fn spawn<T: Task>(args: T::Args) -> Result<Pending<T::Output>> {
    __private::spawn(T::NAME, codec::encode(&args))
}

/// A task running on a worker, whose result is a `T`.
#[must_use = "a task's result is lost without a continuation (then)"]
pub struct Pending<T> {
    task: u64,
    handler: i32,
    _result: std::marker::PhantomData<fn() -> T>,
}

impl<T: codec::Decode + 'static> Pending<T> {
    /// The task's id.
    pub fn id(&self) -> u64 {
        self.task
    }

    /// Calls `then(plugin, result)` on the plugin when the task ends.
    pub fn then<P: Plugin, F>(self, then: F) -> Result<()>
    where
        F: FnOnce(&mut P, Result<T>) -> Result<()> + 'static,
    {
        __private::handlers::continue_with::<P, T, F>(self.handler, then);
        Ok(())
    }
}

/// Declares an event of the plugin's own: one its manifest declares in
/// `integration.events.emit`, with the same argument types. Like the events
/// generated for the host's, it is a unit struct with an `emit` function and
/// [`Event::on`]:
///
/// ```ignore
/// forge_sdk::event! {
///     /// A player was welcomed (forge.toml: `{ name = "greeter.welcomed", args = ["player: str", "score: i64"] }`).
///     pub GreeterWelcomed = "greeter.welcomed"(player: String, score: i64)
/// }
///
/// GreeterWelcomed::emit("ada", 3)?;
/// ```
#[macro_export]
macro_rules! event {
    ($(#[$meta:meta])* $vis:vis $name:ident = $event:literal ($($arg:ident : $ty:ty),* $(,)?)) => {
        $(#[$meta])*
        #[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
        $vis struct $name;

        impl $crate::Event for $name {
            const NAME: &'static str = $event;
            type Args = ($($ty,)*);
        }

        impl $name {
            /// Emits it: delivered to its subscribers at the host's next pump.
            #[allow(dead_code, clippy::too_many_arguments)]
            $vis fn emit($($arg: impl $crate::codec::Arg<$ty>),*) -> $crate::Result<()> {
                #[allow(unused_mut)]
                let mut args = ::std::vec::Vec::new();
                $($crate::codec::Arg::<$ty>::encode_arg(&$arg, &mut args);)*
                $crate::emit_encoded($event, &args)
            }
        }
    };
}

/// Emits event `name` with `args` (encoded): what the generated `emit`
/// functions call.
#[doc(hidden)]
pub fn emit_encoded(name: &str, args: &[u8]) -> Result<()> {
    unsafe { __private::check(__private::sys::emit(name.as_ptr(), name.len(), args.as_ptr(), args.len())) }
}

// ------------------------------------------------------------------ logging

/// The host's log (its `Config::log` sink): each line is tagged with the
/// plugin's id. Works from the plugin and from its tasks.
///
/// ```ignore
/// forge_sdk::info!("loaded {} buffers", buffers.len());
/// forge_sdk::log::warn("no config, using defaults");
/// ```
pub mod log {
    pub use crate::{debug, error, info, trace, warn};

    /// How much a line matters; the host's sink decides which it keeps.
    #[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash)]
    pub enum Level {
        /// The finest detail.
        Trace = 0,
        /// For debugging.
        Debug = 1,
        /// What happens.
        Info = 2,
        /// Something is off, but the plugin goes on.
        Warn = 3,
        /// Something failed.
        Error = 4,
    }

    /// Writes `message` at `level`.
    pub fn write(level: Level, message: &str) {
        // SAFETY: the host reads `message` during the call only.
        unsafe { crate::__private::sys::log(level as i32, message.as_ptr(), message.len()) }
    }

    /// Writes `message` at [`Level::Trace`].
    pub fn trace(message: &str) {
        write(Level::Trace, message)
    }
    /// Writes `message` at [`Level::Debug`].
    pub fn debug(message: &str) {
        write(Level::Debug, message)
    }
    /// Writes `message` at [`Level::Info`].
    pub fn info(message: &str) {
        write(Level::Info, message)
    }
    /// Writes `message` at [`Level::Warn`].
    pub fn warn(message: &str) {
        write(Level::Warn, message)
    }
    /// Writes `message` at [`Level::Error`].
    pub fn error(message: &str) {
        write(Level::Error, message)
    }
}

/// Logs a line at the trace level, formatted like [`format!`].
#[macro_export]
macro_rules! trace {
    ($($arg:tt)+) => { $crate::log::write($crate::log::Level::Trace, &::std::format!($($arg)+)) };
}
/// Logs a line at the debug level, formatted like [`format!`].
#[macro_export]
macro_rules! debug {
    ($($arg:tt)+) => { $crate::log::write($crate::log::Level::Debug, &::std::format!($($arg)+)) };
}
/// Logs a line at the info level, formatted like [`format!`].
#[macro_export]
macro_rules! info {
    ($($arg:tt)+) => { $crate::log::write($crate::log::Level::Info, &::std::format!($($arg)+)) };
}
/// Logs a line at the warn level, formatted like [`format!`].
#[macro_export]
macro_rules! warn {
    ($($arg:tt)+) => { $crate::log::write($crate::log::Level::Warn, &::std::format!($($arg)+)) };
}
/// Logs a line at the error level, formatted like [`format!`].
#[macro_export]
macro_rules! error {
    ($($arg:tt)+) => { $crate::log::write($crate::log::Level::Error, &::std::format!($($arg)+)) };
}

// ------------------------------------------------------------------ plugins

/// Implement this and export it with [`export_plugin!`].
pub trait Plugin: Default + 'static {
    /// After every plugin is loaded (the host's `Runtime::start`): subscribe
    /// to events here.
    fn on_load(&mut self) -> Result<()> {
        Ok(())
    }
    /// Before the host unloads the plugins (`Runtime::stop`).
    fn on_unload(&mut self) -> Result<()> {
        Ok(())
    }
}

/// Exports the hooks of a [`Plugin`] type, and what the host uses to call it.
/// [`plugin`] does it for you, and subscribes the handlers marked [`on`];
/// without it, subscribe them in `on_load`.
///
/// ```ignore
/// export_plugin!(MyPlugin);
/// ```
#[macro_export]
macro_rules! export_plugin {
    ($ty:ty) => {
        $crate::export_plugin!(@exports $ty, |_: &mut $ty| -> $crate::Result<()> { Ok(()) });
    };
    // Exports, with what subscribes its handlers before on_load.
    (@exports $ty:ty, $subscribe:expr) => {
        const _: () = {
            static PLUGIN: $crate::__private::Slot<$ty> = $crate::__private::Slot::new();

            #[unsafe(no_mangle)]
            pub extern "C" fn forge_on_load() -> i32 {
                PLUGIN.run(|plugin: &mut $ty| {
                    ($subscribe)(plugin)?;
                    <$ty as $crate::Plugin>::on_load(plugin)
                })
            }
            #[unsafe(no_mangle)]
            pub extern "C" fn forge_on_unload() -> i32 {
                PLUGIN.run(<$ty as $crate::Plugin>::on_unload)
            }
            #[unsafe(no_mangle)]
            pub extern "C" fn forge_dispatch(handler: i32, ptr: u32, len: u32) -> i32 {
                PLUGIN.dispatch(handler, ptr, len)
            }
            #[unsafe(no_mangle)]
            pub extern "C" fn forge_alloc(len: usize) -> *mut u8 {
                $crate::__private::alloc(len)
            }
            #[unsafe(no_mangle)]
            pub extern "C" fn forge_scratch() -> u64 {
                $crate::__private::scratch()
            }
        };
    };
}

// ------------------------------------------------------------------ structured values

/// The Forge encoding of structured values (docs/encoding.md in the Forge
/// repository): what records, lists and optionals become between a plugin and
/// the host. Generated bindings implement [`codec::Encode`] and
/// [`codec::Decode`] for the host's records; plugins rarely need this module
/// directly.
pub mod codec {
    use crate::{Error, Result};

    /// Deepest nesting of lists, options and records the decoder accepts.
    pub const MAX_DEPTH: u32 = 64;

    /// A value that can be written in the Forge encoding.
    pub trait Encode {
        /// Appends the encoding of `self` to `out`.
        fn encode(&self, out: &mut Vec<u8>);
    }

    /// A value that can be read from the Forge encoding.
    pub trait Decode: Sized {
        /// Reads a value, checking every bound.
        fn decode(r: &mut Reader<'_>) -> Result<Self>;
    }

    /// The encoding of `v`.
    pub fn encode<T: Encode + ?Sized>(v: &T) -> Vec<u8> {
        let mut out = Vec::new();
        v.encode(&mut out);
        out
    }

    /// The `T` encoded in `bytes`, all of them.
    pub fn decode<T: Decode>(bytes: &[u8]) -> Result<T> {
        let mut r = Reader::new(bytes);
        let v = T::decode(&mut r)?;
        r.finish()?;
        Ok(v)
    }

    fn invalid(what: &str) -> Error {
        Error::new(format!("invalid encoded value: {what}"))
    }

    fn length(out: &mut Vec<u8>, n: usize) {
        // Values a plugin can hold fit in u32 (wasm32).
        out.extend_from_slice(&(n as u32).to_le_bytes());
    }

    /// Reads encoded values, checking every bound.
    pub struct Reader<'a> {
        bytes: &'a [u8],
        depth: u32,
    }

    impl<'a> Reader<'a> {
        /// A reader of `bytes`.
        pub fn new(bytes: &'a [u8]) -> Self {
            Reader { bytes, depth: 0 }
        }

        /// The next `n` bytes.
        pub fn take(&mut self, n: usize) -> Result<&'a [u8]> {
            if n > self.bytes.len() {
                return Err(invalid("truncated"));
            }
            let (head, tail) = self.bytes.split_at(n);
            self.bytes = tail;
            Ok(head)
        }

        fn array<const N: usize>(&mut self) -> Result<[u8; N]> {
            Ok(self.take(N)?.try_into().unwrap())
        }

        /// A length or count.
        pub fn u32(&mut self) -> Result<u32> {
            Ok(u32::from_le_bytes(self.array()?))
        }

        /// A byte that must be 0 or 1 (bool, option).
        pub fn flag(&mut self) -> Result<bool> {
            match self.array::<1>()?[0] {
                0 => Ok(false),
                1 => Ok(true),
                _ => Err(invalid("flag byte")),
            }
        }

        /// A list's count, refused if the remaining bytes cannot hold that
        /// many elements (each takes at least one).
        pub fn count(&mut self) -> Result<usize> {
            let n = self.u32()? as usize;
            if n > self.bytes.len() {
                return Err(invalid("list longer than its bytes"));
            }
            Ok(n)
        }

        /// One level deeper (a list, an option, a record).
        pub fn enter(&mut self) -> Result<()> {
            self.depth += 1;
            if self.depth > MAX_DEPTH {
                return Err(invalid("nested too deep"));
            }
            Ok(())
        }

        /// One level back up.
        pub fn leave(&mut self) {
            self.depth -= 1;
        }

        /// Fails if bytes remain.
        pub fn finish(&self) -> Result<()> {
            if self.bytes.is_empty() { Ok(()) } else { Err(invalid("trailing bytes")) }
        }
    }

    macro_rules! number {
        ($($t:ty),*) => {$(
            impl Encode for $t {
                fn encode(&self, out: &mut Vec<u8>) {
                    out.extend_from_slice(&self.to_le_bytes());
                }
            }
            impl Decode for $t {
                fn decode(r: &mut Reader<'_>) -> Result<Self> {
                    Ok(<$t>::from_le_bytes(r.array()?))
                }
            }
        )*};
    }
    number!(i32, i64, f64);

    impl Encode for bool {
        fn encode(&self, out: &mut Vec<u8>) {
            out.push(*self as u8);
        }
    }
    impl Decode for bool {
        fn decode(r: &mut Reader<'_>) -> Result<Self> {
            r.flag()
        }
    }

    impl Encode for str {
        fn encode(&self, out: &mut Vec<u8>) {
            length(out, self.len());
            out.extend_from_slice(self.as_bytes());
        }
    }
    impl Encode for String {
        fn encode(&self, out: &mut Vec<u8>) {
            self.as_str().encode(out);
        }
    }
    impl Decode for String {
        fn decode(r: &mut Reader<'_>) -> Result<Self> {
            let n = r.u32()? as usize;
            let bytes = r.take(n)?;
            std::str::from_utf8(bytes).map(str::to_owned).map_err(|_| invalid("string is not UTF-8"))
        }
    }

    /// Bytes (`std::vector<std::byte>` in C++): a length, then the bytes.
    #[derive(Debug, Clone, PartialEq, Eq, Default)]
    pub struct Bytes(pub Vec<u8>);

    /// Appends the encoding of bytes to `out`.
    pub fn encode_bytes(bytes: &[u8], out: &mut Vec<u8>) {
        length(out, bytes.len());
        out.extend_from_slice(bytes);
    }

    impl Encode for Bytes {
        fn encode(&self, out: &mut Vec<u8>) {
            encode_bytes(&self.0, out);
        }
    }
    impl Decode for Bytes {
        fn decode(r: &mut Reader<'_>) -> Result<Self> {
            let n = r.u32()? as usize;
            Ok(Bytes(r.take(n)?.to_vec()))
        }
    }

    impl<T: Encode> Encode for [T] {
        fn encode(&self, out: &mut Vec<u8>) {
            length(out, self.len());
            for v in self {
                v.encode(out);
            }
        }
    }
    impl<T: Encode> Encode for Vec<T> {
        fn encode(&self, out: &mut Vec<u8>) {
            self.as_slice().encode(out);
        }
    }
    impl<T: Decode> Decode for Vec<T> {
        fn decode(r: &mut Reader<'_>) -> Result<Self> {
            r.enter()?;
            let n = r.count()?;
            let mut out = Vec::with_capacity(n);
            for _ in 0..n {
                out.push(T::decode(r)?);
            }
            r.leave();
            Ok(out)
        }
    }

    impl<T: Encode> Encode for Option<T> {
        fn encode(&self, out: &mut Vec<u8>) {
            match self {
                None => out.push(0),
                Some(v) => {
                    out.push(1);
                    v.encode(out);
                }
            }
        }
    }
    impl<T: Decode> Decode for Option<T> {
        fn decode(r: &mut Reader<'_>) -> Result<Self> {
            if !r.flag()? {
                return Ok(None);
            }
            r.enter()?;
            let v = T::decode(r)?;
            r.leave();
            Ok(Some(v))
        }
    }

    impl<T: Encode + ?Sized> Encode for &T {
        fn encode(&self, out: &mut Vec<u8>) {
            (**self).encode(out);
        }
    }

    /// What the `emit` of an [`event!`](crate::event) takes for an argument
    /// of type `T`: a `T`, a reference to one, or its borrowed form (`&str`
    /// for a `String`, a slice for a `Vec<T>`).
    pub trait Arg<T> {
        /// Appends its encoding, as a `T`, to `out`.
        fn encode_arg(&self, out: &mut Vec<u8>);
    }
    impl<T: Encode> Arg<T> for T {
        fn encode_arg(&self, out: &mut Vec<u8>) {
            self.encode(out);
        }
    }
    impl<T: Encode> Arg<T> for &T {
        fn encode_arg(&self, out: &mut Vec<u8>) {
            (**self).encode(out);
        }
    }
    impl Arg<String> for &str {
        fn encode_arg(&self, out: &mut Vec<u8>) {
            (**self).encode(out);
        }
    }
    impl<T: Encode> Arg<Vec<T>> for &[T] {
        fn encode_arg(&self, out: &mut Vec<u8>) {
            (**self).encode(out);
        }
    }

    // Tuples: an event's or a task's arguments, encoded one after the other
    // (like a record's fields).
    macro_rules! tuples {
        ($($a:ident)*) => {
            impl<$($a: Encode),*> Encode for ($($a,)*) {
                #[allow(non_snake_case, unused_variables)]
                fn encode(&self, out: &mut Vec<u8>) {
                    let ($($a,)*) = self;
                    $($a.encode(out);)*
                }
            }
            impl<$($a: Decode),*> Decode for ($($a,)*) {
                #[allow(unused_variables)]
                fn decode(r: &mut Reader<'_>) -> Result<Self> {
                    Ok(($($a::decode(r)?,)*))
                }
            }
        };
    }
    tuples!();
    tuples!(A);
    tuples!(A B);
    tuples!(A B C);
    tuples!(A B C D);
    tuples!(A B C D E);
    tuples!(A B C D E F);
    tuples!(A B C D E F G);
    tuples!(A B C D E F G H);
}

#[doc(hidden)]
pub mod __private {
    pub use crate::{Args, Error, RawValue, Result};
    use std::alloc::{Layout, alloc as raw_alloc};
    use std::cell::UnsafeCell;

    pub mod sys {
        #[link(wasm_import_module = "forge")]
        unsafe extern "C" {
            pub fn error(msg: *const u8, len: usize);
            pub fn log(level: i32, msg: *const u8, len: usize);
            pub fn result(data: *const u8, len: usize);
            pub fn subscribe(name: *const u8, len: usize, handler: i32) -> i32;
            pub fn unsubscribe(subscription: i32);
            pub fn emit(name: *const u8, len: usize, args: *const u8, args_len: usize) -> u64;
            pub fn permission(name: *const u8, len: usize) -> i32;
            pub fn request(name: *const u8, len: usize, handler: i32) -> u64;
            pub fn spawn(
                task: *const u8,
                task_len: usize,
                args: *const u8,
                args_len: usize,
                handler: i32,
                out: *mut i64,
            ) -> u64;
        }
    }

    /// What the host calls back through forge_dispatch: event handlers and
    /// task continuations, by id. A plugin instance is single-threaded, and
    /// the host never re-enters it, but a handler may add or remove others
    /// while it runs.
    pub mod handlers {
        use super::{Result, report};
        use std::any::Any;
        use std::cell::UnsafeCell;
        use std::collections::BTreeMap;

        type Callback = Box<dyn FnMut(&mut dyn Any, &[u8]) -> i32>;

        struct Entry {
            // Boxed: its address stays the same while the map changes. None
            // for a task's whose continuation is not given yet.
            callback: Option<Box<Callback>>,
            live: bool,    // false once removed while it runs: dropped after
            running: bool, // still true after a trap (the instance goes on)
            task: bool,    // a task's: called once, then removed
        }

        struct Table {
            next: i32,
            entries: BTreeMap<i32, Entry>,
        }

        struct Cell(UnsafeCell<Table>);
        // SAFETY: a plugin instance is single-threaded.
        unsafe impl Sync for Cell {}
        static TABLE: Cell = Cell(UnsafeCell::new(Table { next: 0, entries: BTreeMap::new() }));

        #[allow(clippy::mut_from_ref)]
        fn table() -> &'static mut Table {
            // SAFETY: single-threaded; no reference outlives the functions below,
            // which never call a callback while holding one.
            unsafe { &mut *TABLE.0.get() }
        }

        /// A new entry; its id.
        pub fn add(callback: Option<Callback>, task: bool) -> i32 {
            let t = table();
            let id = t.next;
            t.next = t.next.wrapping_add(1).max(0);
            t.entries.insert(id, Entry { callback: callback.map(Box::new), live: true, running: false, task });
            id
        }

        pub fn remove(id: i32) {
            let t = table();
            if let Some(e) = t.entries.get_mut(&id) {
                if e.running {
                    e.live = false; // dropped when it returns
                } else {
                    t.entries.remove(&id);
                }
            }
        }

        /// Gives task continuation `id` its callback.
        pub fn continue_with<P, T, F>(id: i32, then: F)
        where
            P: crate::Plugin,
            T: crate::codec::Decode + 'static,
            F: FnOnce(&mut P, Result<T>) -> Result<()> + 'static,
        {
            let mut then = Some(then);
            let callback: Callback = Box::new(move |plugin, payload| {
                let plugin = plugin.downcast_mut::<P>().expect("forge: the plugin's type");
                let Some(then) = then.take() else { return 0 };
                match then(plugin, super::task_outcome::<T>(payload)) {
                    Ok(()) => 0,
                    Err(e) => report(e, i32::MIN),
                }
            });
            if let Some(e) = table().entries.get_mut(&id) {
                e.callback = Some(Box::new(callback));
            }
        }

        /// Gives permission request `id` its callback (the answer: payload `u8 granted`).
        pub fn answer_with<P, F>(id: i32, then: F)
        where
            P: crate::Plugin,
            F: FnOnce(&mut P, bool) -> Result<()> + 'static,
        {
            let mut then = Some(then);
            let callback: Callback = Box::new(move |plugin, payload| {
                let plugin = plugin.downcast_mut::<P>().expect("forge: the plugin's type");
                let Some(then) = then.take() else { return 0 };
                match then(plugin, payload.first() == Some(&1)) {
                    Ok(()) => 0,
                    Err(e) => report(e, i32::MIN),
                }
            });
            if let Some(e) = table().entries.get_mut(&id) {
                e.callback = Some(Box::new(callback));
            }
        }

        /// Calls entry `id` with `payload`: its result, 0 if it is gone.
        pub fn call(id: i32, plugin: &mut dyn Any, payload: &[u8]) -> i32 {
            let t = table();
            let Some(entry) = t.entries.get_mut(&id) else { return 0 };
            if !entry.live {
                // Removed while it ran, and that call trapped.
                t.entries.remove(&id);
                return 0;
            }
            let Some(callback) = entry.callback.as_deref_mut() else {
                // A task ended before a continuation was given (none will
                // be): its failure goes to the host's log.
                t.entries.remove(&id);
                return match super::task_error(payload) {
                    None => 0,
                    Some(e) => report(e, i32::MIN),
                };
            };
            // The host never re-enters the plugin: `running` still set is a
            // call that trapped, and this one may go on.
            entry.running = true;
            let callback: *mut Callback = callback;
            // SAFETY: the box stays where it is while `running` (remove only
            // marks it), and no reference to the table is held across the call.
            let result = unsafe { (*callback)(plugin, payload) };
            let t = table();
            if let Some(e) = t.entries.get_mut(&id) {
                e.running = false;
                if !e.live || e.task {
                    t.entries.remove(&id);
                }
            }
            result
        }
    }

    /// Subscribes `handler` to event `E`.
    pub fn subscribe<P, E, H>(mut handler: H) -> Result<crate::Subscription>
    where
        P: crate::Plugin,
        E: crate::Event + ?Sized,
        H: crate::Handler<P, E::Args>,
    {
        let id = handlers::add(
            Some(Box::new(move |plugin, payload| {
                let plugin = plugin.downcast_mut::<P>().expect("forge: the plugin's type");
                let result = crate::codec::decode::<E::Args>(payload).and_then(|args| handler.call(plugin, args));
                match result {
                    Ok(handled) => handled,
                    Err(e) => report(e, i32::MIN),
                }
            })),
            false,
        );
        let sub = unsafe { sys::subscribe(E::NAME.as_ptr(), E::NAME.len(), id) };
        if sub < 0 {
            handlers::remove(id);
            return Err(if sub == -2 {
                Error::with_code(
                    crate::code::DENIED,
                    format!("event '{}' is not in the plugin's manifest (integration.events.subscribe)", E::NAME),
                )
            } else {
                Error::with_code(crate::code::NOT_FOUND, format!("unknown event '{}'", E::NAME))
            });
        }
        Ok(crate::Subscription { id: sub, handler: id })
    }

    /// Spawns task `name` with its encoded arguments.
    pub fn spawn<T>(name: &str, args: Vec<u8>) -> Result<crate::Pending<T>> {
        let handler = handlers::add(None, true);
        let mut task: i64 = 0;
        let status = unsafe { sys::spawn(name.as_ptr(), name.len(), args.as_ptr(), args.len(), handler, &mut task) };
        if let Err(e) = unsafe { check(status) } {
            handlers::remove(handler);
            return Err(e);
        }
        Ok(crate::Pending { task: task as u64, handler, _result: std::marker::PhantomData })
    }

    /// A task's end, as the host writes it: 1 and the result, or 0, the
    /// error's code and its message.
    pub fn task_outcome<T: crate::codec::Decode>(payload: &[u8]) -> Result<T> {
        if let Some(e) = task_error(payload) {
            return Err(e);
        }
        crate::codec::decode(&payload[1..])
    }

    /// The error of a task's end, if it failed.
    pub fn task_error(payload: &[u8]) -> Option<Error> {
        let mut r = crate::codec::Reader::new(payload);
        match r.flag() {
            Ok(true) => return None,
            Ok(false) => {}
            Err(e) => return Some(e),
        }
        let code = match r.take(4) {
            Ok(b) => i32::from_le_bytes(b.try_into().unwrap()),
            Err(e) => return Some(e),
        };
        let message = r
            .u32()
            .and_then(|n| r.take(n as usize))
            .map(|m| String::from_utf8_lossy(m).into_owned())
            .unwrap_or_default();
        Some(Error::with_code(code, message))
    }

    /// Runs task `T` (in a worker instance) on the host's bytes `{ptr, len}`:
    /// 0 with its result, or an error code.
    pub fn run_task<T: crate::Task>(ptr: u32, len: u32) -> i32 {
        let args = unsafe { take_raw(ptr, len) };
        let result = crate::codec::decode::<T::Args>(&args).and_then(T::run);
        match result {
            Ok(out) => {
                let bytes = crate::codec::encode(&out);
                unsafe { sys::result(bytes.as_ptr(), bytes.len()) };
                0
            }
            Err(e) => {
                let code = if e.code == 0 { crate::code::FAILED } else { e.code };
                report(e, code)
            }
        }
    }

    /// Buffer for the host to fill; ownership passes back to Rust as a `Vec<u8>`.
    pub fn alloc(len: usize) -> *mut u8 {
        if len == 0 {
            return std::ptr::NonNull::<u8>::dangling().as_ptr(); // zero-sized allocations are UB
        }
        match Layout::array::<u8>(len) {
            Ok(layout) => unsafe { raw_alloc(layout) },
            Err(_) => std::ptr::null_mut(),
        }
    }

    /// The block the host writes event arguments and string results into when
    /// they fit, instead of calling forge_alloc each time (a call into the
    /// plugin). Its contents are copied out at once: the next write reuses it.
    const SCRATCH_SIZE: usize = 64 * 1024;
    struct Scratch(UnsafeCell<[u8; SCRATCH_SIZE]>);
    // SAFETY: a plugin instance is single-threaded.
    unsafe impl Sync for Scratch {}
    static SCRATCH: Scratch = Scratch(UnsafeCell::new([0; SCRATCH_SIZE]));

    /// For the host, once: `ptr << 32 | size`.
    pub fn scratch() -> u64 {
        ((SCRATCH.0.get() as usize as u64) << 32) | SCRATCH_SIZE as u64
    }

    /// The host's bytes at `{ptr, len}`: copied out of the scratch block, or
    /// taken (a buffer the host got from forge_alloc).
    pub(crate) unsafe fn take_bytes(ptr: u32, len: u32) -> Vec<u8> {
        if ptr as usize == SCRATCH.0.get() as usize {
            unsafe { std::slice::from_raw_parts(ptr as *const u8, len as usize) }.to_vec()
        } else {
            unsafe { Vec::from_raw_parts(ptr as *mut u8, len as usize, len as usize) }
        }
    }

    /// The same, empty for no bytes.
    pub unsafe fn take_raw(ptr: u32, len: u32) -> Vec<u8> {
        if len == 0 { Vec::new() } else { unsafe { take_bytes(ptr, len) } }
    }

    /// Takes a host-written encoded value `{ptr, len}` and decodes it.
    pub unsafe fn take_decoded<T: crate::codec::Decode>([ptr, len]: [u32; 2]) -> Result<T> {
        let bytes = unsafe { take_raw(ptr, len) };
        crate::codec::decode(&bytes)
    }

    /// Takes a host-written string `{ptr, len}`.
    pub unsafe fn take_string([ptr, len]: [u32; 2]) -> String {
        let bytes = unsafe { take_raw(ptr, len) };
        String::from_utf8(bytes).unwrap_or_else(|e| String::from_utf8_lossy(e.as_bytes()).into_owned())
    }

    /// Status of a service call: 0, or `ptr << 32 | len` of an error message.
    pub unsafe fn check(status: u64) -> Result<()> {
        match status {
            0 => Ok(()),
            s => {
                // The error's code (4 bytes, little-endian), then its message.
                let (ptr, len) = ((s >> 32) as u32, s as u32);
                let bytes = unsafe { take_raw(ptr, len) };
                let (code, message) = match bytes.split_first_chunk::<4>() {
                    Some((code, message)) => (i32::from_le_bytes(*code), message),
                    None => (crate::code::FAILED, &bytes[..]),
                };
                Err(Error::with_code(code, String::from_utf8_lossy(message).into_owned()))
            }
        }
    }

    /// Plugin state storage. A plugin instance is single-threaded and the host
    /// never re-enters a hook, so unsynchronized access is sound.
    pub struct Slot<T>(UnsafeCell<Option<T>>);
    // SAFETY: see above.
    unsafe impl<T> Sync for Slot<T> {}

    impl<T: crate::Plugin> Slot<T> {
        pub const fn new() -> Self {
            Slot(UnsafeCell::new(None))
        }

        #[allow(clippy::mut_from_ref)]
        fn plugin(&self) -> &mut T {
            unsafe { (*self.0.get()).get_or_insert_with(T::default) }
        }

        pub fn run(&self, hook: impl FnOnce(&mut T) -> Result<()>) -> i32 {
            match hook(self.plugin()) {
                Ok(()) => 0,
                Err(e) => report(e, 1),
            }
        }

        /// A handler's result (or a continuation's), i32::MIN when it failed.
        pub fn dispatch(&self, handler: i32, ptr: u32, len: u32) -> i32 {
            let payload = unsafe { take_raw(ptr, len) };
            handlers::call(handler, self.plugin(), &payload)
        }
    }

    impl<T: crate::Plugin> Default for Slot<T> {
        fn default() -> Self {
            Self::new()
        }
    }

    pub(crate) fn report(e: Error, status: i32) -> i32 {
        unsafe { sys::error(e.message.as_ptr(), e.message.len()) };
        status
    }
}

/// Everything a plugin usually needs.
pub mod prelude {
    pub use crate::{
        Args, Error, Event, Handled, Handler, IntoValue, Pending, Plugin, Result, Subscription, Task, code,
        export_plugin, on, permissions, plugin, spawn, task,
    };
}

#[cfg(test)]
mod tests {
    use crate::codec::{Bytes, decode, encode};

    #[test]
    fn round_trips() {
        let list = vec![Some("é".to_string()), None];
        assert_eq!(decode::<Vec<Option<String>>>(&encode(&list)).unwrap(), list);
        assert_eq!(encode(&vec![1i32, 2]), [2, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0]);
        assert_eq!(decode::<Bytes>(&encode(&Bytes(vec![0, 255]))).unwrap(), Bytes(vec![0, 255]));
        assert_eq!(decode::<f64>(&encode(&1.5f64)).unwrap(), 1.5);
    }

    #[test]
    fn tuples_are_fields_one_after_another() {
        let args = (7i64, "hi".to_string(), Some(true));
        let bytes = encode(&args);
        assert_eq!(bytes, [7, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0, b'h', b'i', 1, 1]);
        assert_eq!(decode::<(i64, String, Option<bool>)>(&bytes).unwrap(), args);
        assert!(encode(&()).is_empty());
        assert!(decode::<()>(&[]).is_ok());
        assert!(decode::<(i32,)>(&[1, 0, 0, 0, 0]).is_err()); // trailing
    }

    #[test]
    fn task_outcomes() {
        let mut ok = vec![1u8];
        ok.extend(encode(&"done".to_string()));
        assert_eq!(crate::__private::task_outcome::<String>(&ok).unwrap(), "done");
        let mut failed = vec![0u8];
        failed.extend(5i32.to_le_bytes());
        failed.extend(encode(&"nope".to_string()));
        let e = crate::__private::task_outcome::<String>(&failed).unwrap_err();
        assert_eq!((e.code, e.message.as_str()), (5, "nope"));
        assert!(crate::__private::task_error(&ok).is_none());
    }

    #[test]
    fn refuses_hostile_input() {
        // A count the bytes cannot hold: refused before allocating.
        assert!(decode::<Vec<String>>(&[0xff, 0xff, 0xff, 0xff]).is_err());
        assert!(decode::<Vec<i32>>(&[1, 0, 0, 0, 1, 0]).is_err()); // truncated
        assert!(decode::<i32>(&[1, 0, 0, 0, 9]).is_err()); // trailing
        assert!(decode::<bool>(&[2]).is_err());
        assert!(decode::<Option<i32>>(&[7]).is_err());
        assert!(decode::<String>(&[2, 0, 0, 0, 0xc0, 0xaf]).is_err()); // overlong UTF-8
        // Nesting deeper than MAX_DEPTH.
        let deep = vec![1u8; 100];
        type Deep = Option<Option<Option<Option<Option<Option<Option<Option<bool>>>>>>>>;
        assert!(decode::<Deep>(&deep[..9]).is_ok());
        let mut nested = Vec::new();
        for _ in 0..70 {
            nested.extend_from_slice(&[1, 0, 0, 0]);
        }
        nested.extend_from_slice(&[0, 0, 0, 0]);
        fn depth(bytes: &[u8]) -> crate::Result<()> {
            // 70 nested lists, decoded through a recursive type-erased reader.
            let mut r = crate::codec::Reader::new(bytes);
            fn list(r: &mut crate::codec::Reader<'_>, left: u32) -> crate::Result<()> {
                r.enter()?;
                let n = r.count()?;
                for _ in 0..n {
                    if left > 0 {
                        list(r, left - 1)?;
                    }
                }
                r.leave();
                Ok(())
            }
            list(&mut r, 70)?;
            r.finish()
        }
        assert!(depth(&nested).is_err());
    }
}
