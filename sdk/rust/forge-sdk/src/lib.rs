//! Forge plugin SDK: write sandboxed WASM plugins that use services provided
//! by a host application (or by native libraries it loads).
//!
//! Services are typed modules generated from the host's signatures
//! (`forge-bindgen`, or `forge::write_rust_bindings` in the host), so a wrong
//! call is a Rust compile error, and a plugin built against other services is
//! refused when it is loaded:
//!
//! ```ignore
//! use forge_sdk::prelude::*;
//! use forge_sdk::services::kv;
//!
//! #[derive(Default)]
//! struct MyPlugin;
//!
//! impl Plugin for MyPlugin {
//!     fn on_load(&mut self) -> Result<()> {
//!         kv::set("greeting", "hello")?;
//!         subscribe("app.tick")?;
//!         Ok(())
//!     }
//!
//!     fn on_event(&mut self, event: &Event) -> Result<i32> {
//!         if event.is("app.tick") {
//!             let n: i64 = kv::size()?;
//!             emit("my.status", &("keys: ", n));
//!         }
//!         Ok(0) // not handled: the next subscriber gets it too
//!     }
//! }
//!
//! export_plugin!(MyPlugin);
//! ```
//!
//! Work in parallel goes to workers: [`spawn`] runs [`Plugin::worker`] on another
//! thread, in another instance of the plugin (its own memory: only `input`
//! goes over), and its end comes back as a "forge.worker" event ([`Event::worker`]).

#![warn(missing_docs)]

use std::fmt;

/// One module per service, one function per method, generated from the host's
/// services (see `FORGE_BINDINGS` in this crate's build script).
#[allow(missing_docs)]
pub mod services {
    include!(concat!(env!("OUT_DIR"), "/services.rs"));
}

// ------------------------------------------------------------------ errors

/// An error from a service call, or one a plugin reports to the host.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Error(pub String);

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(&self.0)
    }
}

impl std::error::Error for Error {}

impl From<&str> for Error {
    fn from(s: &str) -> Self {
        Error(s.to_owned())
    }
}

impl From<String> for Error {
    fn from(s: String) -> Self {
        Error(s)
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

/// An event argument.
#[derive(Debug, Clone, PartialEq)]
#[allow(missing_docs)]
pub enum Value {
    I32(i32),
    I64(i64),
    F64(f64),
    Bool(bool),
    Str(String),
}

/// An event a plugin subscribed to (or a worker's end, "forge.worker").
#[derive(Debug, Clone)]
pub struct Event {
    /// Its id, the same for every plugin during a run.
    pub id: i32,
    /// Its name, as subscribed to.
    pub name: &'static str,
    /// Its arguments.
    pub args: Vec<Value>,
}

/// A worker's end: [`spawn`]'s task id, its job, and what it returned.
#[derive(Debug, Clone)]
pub struct WorkerDone<'a> {
    /// The id [`spawn`] returned.
    pub task: u64,
    /// The job given to [`spawn`].
    pub job: &'a str,
    /// What [`Plugin::worker`] returned.
    pub result: std::result::Result<&'a str, &'a str>,
}

impl Event {
    /// Whether it is the event `name`.
    pub fn is(&self, name: &str) -> bool {
        self.name == name
    }
    /// Argument `i` if it is a string.
    pub fn str(&self, i: usize) -> Option<&str> {
        match self.args.get(i) {
            Some(Value::Str(s)) => Some(s),
            _ => None,
        }
    }
    /// Argument `i` if it is an i32.
    pub fn i32(&self, i: usize) -> Option<i32> {
        match self.args.get(i) {
            Some(Value::I32(v)) => Some(*v),
            _ => None,
        }
    }
    /// Argument `i` if it is an i64 (or an i32).
    pub fn i64(&self, i: usize) -> Option<i64> {
        match self.args.get(i) {
            Some(Value::I64(v)) => Some(*v),
            Some(Value::I32(v)) => Some(*v as i64),
            _ => None,
        }
    }
    /// Argument `i` if it is an f64.
    pub fn f64(&self, i: usize) -> Option<f64> {
        match self.args.get(i) {
            Some(Value::F64(v)) => Some(*v),
            _ => None,
        }
    }
    /// Argument `i` if it is a bool.
    pub fn bool(&self, i: usize) -> Option<bool> {
        match self.args.get(i) {
            Some(Value::Bool(v)) => Some(*v),
            _ => None,
        }
    }
    /// For "forge.worker": the task that ended.
    pub fn worker(&self) -> Option<WorkerDone<'_>> {
        if !self.is("forge.worker") {
            return None;
        }
        let output = self.str(3).unwrap_or("");
        Some(WorkerDone {
            task: self.i64(0)? as u64,
            job: self.str(1)?,
            result: if self.bool(2)? { Ok(output) } else { Err(output) },
        })
    }
}

/// Delivers the event `name` to this plugin's [`Plugin::on_event`] from now on.
pub fn subscribe(name: &str) -> Result<i32> {
    let id = unsafe { __private::sys::subscribe(name.as_ptr(), name.len()) };
    if id < 0 {
        return Err(Error(format!("cannot subscribe to {name}")));
    }
    __private::name_event(id, name);
    Ok(id)
}

/// No more deliveries of the event `name` to this plugin. An event costs
/// nothing to the plugins not subscribed to it: unsubscribe from frequent ones
/// while they are not needed.
pub fn unsubscribe(name: &str) {
    unsafe { __private::sys::unsubscribe(name.as_ptr(), name.len()) };
}

/// Posts the event `name` to everyone subscribed to it (plugins and host),
/// delivered on the host's next pump; from a worker too.
pub fn emit<A: Args + ?Sized>(name: &str, args: &A) {
    let raw = args.to_raw_args();
    unsafe { __private::sys::emit(name.as_ptr(), name.len(), raw.as_ptr(), raw.len()) };
}

/// Runs [`Plugin::worker`]`(job, input)` on a worker thread; its id. The end
/// comes as a "forge.worker" event, without subscribing.
pub fn spawn(job: &str, input: &str) -> Result<u64> {
    let id = unsafe { __private::sys::spawn(job.as_ptr(), job.len(), input.as_ptr(), input.len()) };
    if id < 0 {
        return Err(Error(format!("cannot spawn {job}")));
    }
    Ok(id as u64)
}

// ------------------------------------------------------------------ plugins

/// Implement this and export it with [`export_plugin!`].
pub trait Plugin: Default + 'static {
    /// After every plugin is loaded (the host's `Runtime::start`).
    fn on_load(&mut self) -> Result<()> {
        Ok(())
    }
    /// Before the host unloads the plugins (`Runtime::stop`).
    fn on_unload(&mut self) -> Result<()> {
        Ok(())
    }
    /// An event subscribed to: non-zero when handled (a sent event then goes
    /// no further).
    fn on_event(&mut self, _event: &Event) -> Result<i32> {
        Ok(0)
    }
    /// Runs on a worker (see [`spawn`]), in an instance of its own: no `self`,
    /// and only services callable from any thread.
    fn worker(job: &str, _input: String) -> Result<String> {
        Err(Error(format!("no worker for {job}")))
    }
}

/// Exports the hooks of a [`Plugin`] type, and the allocator the host uses to
/// hand data to the plugin.
#[macro_export]
macro_rules! export_plugin {
    ($ty:ty) => {
        const _: () = {
            static PLUGIN: $crate::__private::Slot<$ty> = $crate::__private::Slot::new();

            #[unsafe(no_mangle)]
            pub extern "C" fn forge_on_load() -> i32 {
                PLUGIN.run(<$ty as $crate::Plugin>::on_load)
            }
            #[unsafe(no_mangle)]
            pub extern "C" fn forge_on_unload() -> i32 {
                PLUGIN.run(<$ty as $crate::Plugin>::on_unload)
            }
            #[unsafe(no_mangle)]
            pub extern "C" fn forge_on_event(event: i32, ptr: u32, len: u32, count: u32) -> i32 {
                PLUGIN.run_event(event, ptr, len, count)
            }
            #[unsafe(no_mangle)]
            pub extern "C" fn forge_worker(job: u32, job_len: u32, input: u32, input_len: u32) -> i32 {
                $crate::__private::run_worker(<$ty as $crate::Plugin>::worker, job, job_len, input, input_len)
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

#[doc(hidden)]
pub mod __private {
    pub use crate::{Args, Error, RawValue, Result};
    use std::alloc::{Layout, alloc as raw_alloc};
    use std::cell::UnsafeCell;

    pub mod sys {
        #[link(wasm_import_module = "forge")]
        unsafe extern "C" {
            pub fn error(msg: *const u8, len: usize);
            pub fn result(data: *const u8, len: usize);
            pub fn subscribe(name: *const u8, len: usize) -> i32;
            pub fn unsubscribe(name: *const u8, len: usize);
            pub fn emit(name: *const u8, len: usize, args: *const crate::RawValue, count: usize);
            pub fn spawn(job: *const u8, job_len: usize, input: *const u8, input_len: usize) -> i64;
        }
    }

    /// Event names by id: those subscribed to, and the worker's.
    struct Names(UnsafeCell<Vec<(i32, &'static str)>>);
    // SAFETY: a plugin instance is single-threaded (workers are other instances).
    unsafe impl Sync for Names {}
    static NAMES: Names = Names(UnsafeCell::new(Vec::new()));

    pub fn name_event(id: i32, name: &str) {
        let names = unsafe { &mut *NAMES.0.get() };
        if !names.iter().any(|(i, _)| *i == id) {
            names.push((id, Box::leak(name.to_owned().into_boxed_str())));
        }
    }

    fn event_name(id: i32) -> &'static str {
        let names = unsafe { &*NAMES.0.get() };
        names.iter().find(|(i, _)| *i == id).map(|(_, n)| *n).unwrap_or("forge.worker")
    }

    /// Takes the event block `{ptr, len}` (records, then their strings) the
    /// host wrote.
    unsafe fn take_values(ptr: u32, len: u32, count: u32) -> Vec<crate::Value> {
        use crate::Value;
        if len == 0 {
            return Vec::new();
        }
        let block = unsafe { take_bytes(ptr, len) };
        let base = ptr as u64;
        (0..count as usize)
            .map(|i| {
                let r = &block[i * 16..i * 16 + 16];
                let ty = u32::from_le_bytes(r[0..4].try_into().unwrap());
                let bits = u64::from_le_bytes(r[8..16].try_into().unwrap());
                match ty {
                    1 => Value::I32(bits as u32 as i32),
                    2 => Value::I64(bits as i64),
                    3 => Value::F64(f64::from_bits(bits)),
                    4 => Value::Bool(bits != 0),
                    _ => {
                        let n = (bits >> 32) as usize;
                        if n == 0 {
                            return Value::Str(String::new());
                        }
                        let at = ((bits & 0xffff_ffff) - base) as usize;
                        Value::Str(String::from_utf8_lossy(&block[at..at + n]).into_owned())
                    }
                }
            })
            .collect()
    }

    pub fn run_worker(
        work: fn(&str, String) -> Result<String>,
        job: u32,
        job_len: u32,
        input: u32,
        input_len: u32,
    ) -> i32 {
        let job = unsafe { take_string([job, job_len]) };
        let input = unsafe { take_string([input, input_len]) };
        match work(&job, input) {
            Ok(out) => {
                unsafe { sys::result(out.as_ptr(), out.len()) };
                0
            }
            Err(e) => report(e, 1),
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

    /// Takes a host-written string `{ptr, len}`.
    pub unsafe fn take_string([ptr, len]: [u32; 2]) -> String {
        if len == 0 {
            return String::new();
        }
        let bytes = unsafe { take_bytes(ptr, len) };
        String::from_utf8(bytes).unwrap_or_else(|e| String::from_utf8_lossy(e.as_bytes()).into_owned())
    }

    /// Status of a service call: 0, or `ptr << 32 | len` of an error message.
    pub unsafe fn check(status: u64) -> Result<()> {
        match status {
            0 => Ok(()),
            s => Err(Error(unsafe { take_string([(s >> 32) as u32, s as u32]) })),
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

        pub fn run(&self, hook: fn(&mut T) -> Result<()>) -> i32 {
            match hook(self.plugin()) {
                Ok(()) => 0,
                Err(e) => report(e, 1),
            }
        }

        /// The handler's result, or i32::MIN when it failed.
        pub fn run_event(&self, event: i32, ptr: u32, len: u32, count: u32) -> i32 {
            let args = unsafe { take_values(ptr, len, count) };
            let event = crate::Event { id: event, name: event_name(event), args };
            match self.plugin().on_event(&event) {
                Ok(r) => r,
                Err(e) => report(e, i32::MIN),
            }
        }
    }

    impl<T: crate::Plugin> Default for Slot<T> {
        fn default() -> Self {
            Self::new()
        }
    }

    fn report(e: Error, status: i32) -> i32 {
        unsafe { sys::error(e.0.as_ptr(), e.0.len()) };
        status
    }
}

/// Everything a plugin usually needs.
pub mod prelude {
    pub use crate::{
        Args, Error, Event, IntoValue, Plugin, Result, Value, emit, export_plugin, spawn, subscribe, unsubscribe,
    };
}
