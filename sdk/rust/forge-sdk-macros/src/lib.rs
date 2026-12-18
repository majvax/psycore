//! The attributes of `forge-sdk`, re-exported by it: use them as
//! `forge_sdk::plugin`, `forge_sdk::on` and `forge_sdk::task` (or from its
//! prelude). They only generate calls to the SDK's typed API (`Event::on`,
//! `Task`, `spawn`), which plugins can also use by hand.
use proc_macro::TokenStream;
use proc_macro2::Span;
use quote::{format_ident, quote, quote_spanned};
use syn::ext::IdentExt;
use syn::punctuated::Punctuated;
use syn::spanned::Spanned;
use syn::{
    Attribute, Error, FnArg, GenericArgument, ImplItem, ItemFn, ItemImpl, Pat, Path, PathArguments, ReturnType, Token,
    Type, parse_macro_input,
};

/// Exports a plugin, and subscribes its event handlers. On the plugin type's
/// inherent `impl` block (the type also implements `forge_sdk::Plugin`, for
/// `on_load` and `on_unload`); it replaces `export_plugin!`:
///
/// ```ignore
/// #[forge_sdk::plugin]
/// impl Greeter {
///     #[on(AppPlayerJoined)]
///     fn joined(&mut self, player: String) -> Result<()> { ... }
/// }
/// ```
///
/// Its handlers are subscribed when the plugin loads, before its `on_load`.
#[proc_macro_attribute]
pub fn plugin(attr: TokenStream, item: TokenStream) -> TokenStream {
    if !attr.is_empty() {
        return Error::new(Span::call_site(), "#[plugin] takes no arguments").to_compile_error().into();
    }
    let mut item = parse_macro_input!(item as ItemImpl);
    match plugin_impl(&mut item) {
        Ok(tokens) => tokens.into(),
        Err(e) => {
            let e = e.to_compile_error();
            quote!(#item #e).into()
        }
    }
}

fn plugin_impl(item: &mut ItemImpl) -> syn::Result<proc_macro2::TokenStream> {
    if let Some((_, path, _)) = &item.trait_ {
        return Err(Error::new_spanned(path, "#[plugin] goes on the plugin type's own impl block, not a trait's"));
    }
    if !item.generics.params.is_empty() {
        return Err(Error::new_spanned(&item.generics, "a plugin type has no generic parameters"));
    }
    let ty = item.self_ty.clone();
    let mut subscriptions = Vec::new();
    let mut errors: Option<Error> = None;
    let mut fail = |e: Error| match &mut errors {
        Some(all) => all.combine(e),
        None => errors = Some(e),
    };
    for impl_item in &mut item.items {
        let ImplItem::Fn(method) = impl_item else { continue };
        let (on, rest): (Vec<Attribute>, Vec<Attribute>) = method.attrs.drain(..).partition(is_on);
        method.attrs = rest;
        if on.is_empty() {
            continue;
        }
        if !takes_mut_self(&method.sig) {
            fail(Error::new(
                method.sig.span(),
                "an event handler takes `&mut self`, then the event's arguments: fn(&mut self, ...) -> Result<()>",
            ));
            continue;
        }
        let name = &method.sig.ident;
        for attr in on {
            match attr.parse_args_with(Punctuated::<Path, Token![,]>::parse_terminated) {
                Ok(events) if !events.is_empty() => {
                    for event in events {
                        subscriptions.push(quote_spanned! {event.span()=>
                            <#event as ::forge_sdk::Event>::on::<#ty, _>(<#ty>::#name)?;
                        });
                    }
                }
                Ok(_) => fail(Error::new_spanned(&attr, "#[on] names one event type or more: #[on(AppTick)]")),
                Err(e) => fail(e),
            }
        }
    }
    if let Some(e) = errors {
        return Err(e);
    }
    Ok(quote! {
        #item

        ::forge_sdk::export_plugin!(@exports #ty, |_: &mut #ty| -> ::forge_sdk::Result<()> {
            #(#subscriptions)*
            ::core::result::Result::Ok(())
        });
    })
}

fn is_on(attr: &Attribute) -> bool {
    let path = attr.path();
    path.is_ident("on")
        || (path.segments.len() == 2 && path.segments[0].ident == "forge_sdk" && path.segments[1].ident == "on")
}

fn takes_mut_self(sig: &syn::Signature) -> bool {
    matches!(sig.inputs.first(), Some(FnArg::Receiver(r)) if r.reference.is_some() && r.mutability.is_some())
}

/// Marks an event handler, a method of a `#[forge_sdk::plugin]` impl block:
/// `#[on(AppTick)] fn tick(&mut self, dt: i64) -> Result<()>`. The event types
/// are generated with the bindings; the method takes their arguments, and
/// returns `Result<()>`, or `Result<bool>` / `Result<i32>` (whether it handled
/// the event). One method can handle several events with the same arguments:
/// `#[on(AppJoined, AppLeft)]`.
#[proc_macro_attribute]
pub fn on(_attr: TokenStream, item: TokenStream) -> TokenStream {
    let e =
        Error::new(Span::call_site(), "#[on] marks a method of a #[forge_sdk::plugin] impl block").to_compile_error();
    let item = proc_macro2::TokenStream::from(item);
    quote!(#e #item).into()
}

/// Makes a function a task: it runs on a worker thread, in another instance
/// of the plugin (its own memory: only its arguments go over), and only
/// services callable from any thread can be called there.
///
/// ```ignore
/// #[forge_sdk::task]
/// fn shout(text: String) -> Result<String> {
///     services::text::upper(&text)
/// }
///
/// shout::spawn(name)?.then(|me: &mut MyPlugin, shouted: Result<String>| { ... })?;
/// ```
///
/// The function becomes a type of the same name implementing
/// `forge_sdk::Task`, with `spawn` taking its arguments, and it is exported
/// to the host as task `shout` (`forge_task_shout`). Its arguments and result
/// are owned values the SDK's codec encodes.
#[proc_macro_attribute]
pub fn task(attr: TokenStream, item: TokenStream) -> TokenStream {
    if !attr.is_empty() {
        return Error::new(Span::call_site(), "#[task] takes no arguments").to_compile_error().into();
    }
    let item = parse_macro_input!(item as ItemFn);
    task_impl(item).unwrap_or_else(|e| e.to_compile_error()).into()
}

fn task_impl(item: ItemFn) -> syn::Result<proc_macro2::TokenStream> {
    let sig = &item.sig;
    if let Some(a) = &sig.asyncness {
        return Err(Error::new_spanned(a, "a task is not async"));
    }
    if !sig.generics.params.is_empty() || sig.generics.where_clause.is_some() {
        return Err(Error::new_spanned(&sig.generics, "a task has no generic parameters"));
    }
    if let Some(v) = &sig.variadic {
        return Err(Error::new_spanned(v, "a task is not variadic"));
    }
    let mut pats = Vec::new();
    let mut names = Vec::new();
    let mut types = Vec::new();
    for (i, input) in sig.inputs.iter().enumerate() {
        let FnArg::Typed(arg) = input else {
            return Err(Error::new_spanned(input, "a task is a free function: it has no self"));
        };
        if matches!(*arg.ty, Type::Reference(_)) {
            return Err(Error::new_spanned(&arg.ty, "a task's arguments are owned values (String, not &str)"));
        }
        names.push(match &*arg.pat {
            Pat::Ident(p) if p.subpat.is_none() => p.ident.clone(),
            _ => format_ident!("arg{}", i),
        });
        pats.push(arg.pat.clone());
        types.push(arg.ty.clone());
    }
    let output = result_type(&sig.output)?;
    let ret = &sig.output;
    let (vis, name, attrs, body) = (&item.vis, &sig.ident, &item.attrs, &item.block);
    let task_name = name.unraw().to_string();
    let export = format!("forge_task_{task_name}");
    Ok(quote! {
        #(#attrs)*
        #[allow(non_camel_case_types)]
        #[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
        #vis struct #name;

        impl ::forge_sdk::Task for #name {
            const NAME: &'static str = #task_name;
            type Args = (#(#types,)*);
            type Output = #output;
            #[allow(unused_parens)]
            fn run((#(#pats,)*): Self::Args) #ret #body
        }

        impl #name {
            /// Runs the task on a worker thread; its result goes to the
            /// continuation given to `then`.
            #[allow(dead_code)]
            #vis fn spawn(#(#names: #types),*) -> ::forge_sdk::Result<::forge_sdk::Pending<#output>> {
                ::forge_sdk::spawn::<#name>((#(#names,)*))
            }
        }

        const _: () = {
            #[unsafe(export_name = #export)]
            pub extern "C" fn __forge_task(args: u32, len: u32) -> i32 {
                ::forge_sdk::__private::run_task::<#name>(args, len)
            }
        };
    })
}

/// `T` of a `-> Result<T>` (forge_sdk's, or any path ending in `Result` with
/// one argument).
fn result_type(output: &ReturnType) -> syn::Result<Type> {
    let wrong = || Error::new_spanned(output, "a task returns forge_sdk::Result<T>");
    let ReturnType::Type(_, ty) = output else { return Err(wrong()) };
    let Type::Path(path) = &**ty else { return Err(wrong()) };
    let last = path.path.segments.last().ok_or_else(wrong)?;
    if last.ident != "Result" {
        return Err(wrong());
    }
    let PathArguments::AngleBracketed(args) = &last.arguments else { return Err(wrong()) };
    match args.args.iter().collect::<Vec<_>>().as_slice() {
        [GenericArgument::Type(t)] => Ok(t.clone()),
        _ => Err(wrong()),
    }
}
