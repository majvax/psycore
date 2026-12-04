//! Forge plugin SDK: write WASM plugins that use services from native libraries.
//!
//! Services are typed modules generated from the libraries' signatures
//! (`Forge --bindings`), so a wrong call is a Rust compile error:
//!
//! ```ignore
//! use forge_sdk::prelude::*;
//! use forge_sdk::services::logger;
//!
//! #[derive(Default)]
//! struct MyPlugin;
//!
//! impl Plugin for MyPlugin {
//!     fn on_call(&mut self) -> Result<()> {
//!         logger::log(("hello ", 42))?;
//!         let n: i64 = logger::count()?;
//!         Ok(())
//!     }
//! }
//!
//! export_plugin!(MyPlugin);
//! ```

use std::fmt;

/// One module per service, one function per method.
pub mod services {
    include!(concat!(env!("OUT_DIR"), "/services.rs"));
}

// ------------------------------------------------------------------ errors

#[derive(Debug, Clone)]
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

pub type Result<T> = std::result::Result<T, Error>;

// ------------------------------------------------------------------ variadic arguments

/// One variadic argument as the host reads it. Types match sdk/forge_abi.h.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct RawValue {
    ty: u32,
    bits: u64,
}

/// A type that can be passed as a variadic argument.
pub trait IntoValue {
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
tuple_args!(A B);
tuple_args!(A B C);
tuple_args!(A B C D);
tuple_args!(A B C D E);
tuple_args!(A B C D E F);
tuple_args!(A B C D E F G);
tuple_args!(A B C D E F G H);

// ------------------------------------------------------------------ plugins

/// Implement this and export it with [`export_plugin!`].
pub trait Plugin: Default + 'static {
    fn on_load(&mut self) -> Result<()> {
        Ok(())
    }
    fn on_call(&mut self) -> Result<()> {
        Ok(())
    }
    fn on_unload(&mut self) -> Result<()> {
        Ok(())
    }
}

/// Exports the lifecycle hooks of a [`Plugin`] type, and the allocator the host
/// uses to hand strings to the plugin.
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
            pub extern "C" fn forge_on_call() -> i32 {
                PLUGIN.run(<$ty as $crate::Plugin>::on_call)
            }
            #[unsafe(no_mangle)]
            pub extern "C" fn forge_on_unload() -> i32 {
                PLUGIN.run(<$ty as $crate::Plugin>::on_unload)
            }
            #[unsafe(no_mangle)]
            pub extern "C" fn forge_alloc(len: usize) -> *mut u8 {
                $crate::__private::alloc(len)
            }
        };
    };
}

#[doc(hidden)]
pub mod __private {
    pub use crate::{Args, Error, RawValue, Result};
    use std::alloc::{alloc as raw_alloc, Layout};
    use std::cell::UnsafeCell;

    mod sys {
        #[link(wasm_import_module = "forge")]
        unsafe extern "C" {
            pub fn error(msg: *const u8, len: usize);
        }
    }

    /// Buffer for the host to fill; ownership passes back to Rust as a `Vec<u8>`.
    pub fn alloc(len: usize) -> *mut u8 {
        unsafe { raw_alloc(Layout::array::<u8>(len).unwrap()) }
    }

    /// Takes ownership of a host-written string `{ptr, len}`.
    pub unsafe fn take_string([ptr, len]: [u32; 2]) -> String {
        if len == 0 {
            return String::new();
        }
        let bytes = unsafe { Vec::from_raw_parts(ptr as *mut u8, len as usize, len as usize) };
        String::from_utf8(bytes).unwrap_or_else(|e| String::from_utf8_lossy(e.as_bytes()).into_owned())
    }

    /// Status of a service call: 0, or `ptr << 32 | len` of an error message.
    pub unsafe fn check(status: u64) -> Result<()> {
        match status {
            0 => Ok(()),
            s => Err(Error(unsafe { take_string([(s >> 32) as u32, s as u32]) })),
        }
    }

    /// Plugin state storage. WASM plugins are single-threaded and hooks are
    /// never re-entered, so unsynchronized access is sound.
    pub struct Slot<T>(UnsafeCell<Option<T>>);
    unsafe impl<T> Sync for Slot<T> {}

    impl<T: crate::Plugin> Slot<T> {
        pub const fn new() -> Self {
            Slot(UnsafeCell::new(None))
        }

        pub fn run(&self, hook: fn(&mut T) -> Result<()>) -> i32 {
            let plugin = unsafe { (*self.0.get()).get_or_insert_with(T::default) };
            match hook(plugin) {
                Ok(()) => 0,
                Err(e) => {
                    unsafe { sys::error(e.0.as_ptr(), e.0.len()) };
                    1
                }
            }
        }
    }
}

pub mod prelude {
    pub use crate::{export_plugin, Args, Error, IntoValue, Plugin, Result};
}
