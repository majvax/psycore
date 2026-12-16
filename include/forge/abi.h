/*
 * Forge C ABI: the only contract between a Forge host and the native code that
 * provides services to plugins.
 *
 * Services come from a "library": either a shared object (.dll / .so / .dylib)
 * exporting
 *
 *     int32_t forge_library_init(const forge_registrar* registrar);
 *
 * or the same init function linked into the host application itself (see
 * forge::Registry::add_library), which needs no shared object at all.
 *
 * During init the library registers services (named objects) and their methods,
 * each with a signature. The host exposes every method to WASM plugins as a typed
 * import `<service>.<method>(<params>)-><result>`, so a plugin calling a method
 * that does not exist, or with the wrong types, is rejected when it is loaded.
 *
 * Libraries call plugins back through events (forge_events): a plugin subscribes
 * to the names it wants ("app.tick"); an event nobody subscribed to costs a
 * lookup in an array.
 *
 * This header is C99 and has no dependencies: native libraries can be written in
 * any language that can export a C function.
 */
#ifndef FORGE_ABI_H
#define FORGE_ABI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Bumped on any incompatible change. A library built for another version is
 * refused by the host (forge_library_init gets a registrar it rejects). */
#define FORGE_ABI_VERSION 3u
#define FORGE_LIBRARY_INIT_SYMBOL "forge_library_init"

/* Value types. I32..STR double as indices (+1) of forge::value's variant. */
enum {
    FORGE_TYPE_VOID = 0, /* results only */
    FORGE_TYPE_I32 = 1,
    FORGE_TYPE_I64 = 2,
    FORGE_TYPE_F64 = 3,
    FORGE_TYPE_BOOL = 4,
    FORGE_TYPE_STR = 5, /* UTF-8, not null-terminated */
    FORGE_TYPE_ARGS = 6, /* params only, alone: any number of values of any type */
};

typedef struct forge_str {
    const char* data;
    size_t len;
} forge_str;

typedef struct forge_value {
    uint8_t type;
    union {
        int32_t i32;
        int64_t i64;
        double f64;
        bool b;
        forge_str str;
    } as;
} forge_value;

/* Method flags. */
enum {
    /* Safe to call from any thread: plugins' workers may call it (the others
     * are only callable from the main thread; a worker calling them gets an
     * error). */
    FORGE_METHOD_ANY_THREAD = 1u,
};

typedef struct forge_signature {
    const uint8_t* params; /* FORGE_TYPE_* per parameter */
    const char* const* param_names; /* for generated bindings; may be null */
    uint32_t param_count;
    uint8_t result; /* FORGE_TYPE_* */
    uint32_t flags; /* FORGE_METHOD_* */
} forge_signature;

/* One method invocation. Arguments already match the signature: for
 * FORGE_TYPE_ARGS they are the variadic values. Strings in `args` point into
 * the plugin's memory and are only valid during the call. */
typedef struct forge_call {
    const char* caller; /* name of the calling plugin */
    const forge_value* args;
    size_t arg_count;
    forge_value result; /* set by the method for scalar results */
    void* ctx;
    void (*return_str)(void* ctx, const char* data, size_t len); /* copied */
    void (*fail)(void* ctx, const char* msg, size_t len); /* copied */
} forge_call;

/* Must not throw / unwind. Report errors with call->fail. */
typedef void (*forge_method_fn)(void* instance, forge_call* call);

/* Events, from libraries (and the host) to plugins. Ids come from `intern`
 * (the same name gives the same id, in every library); values are copied
 * before `post` returns, and only read during `send`. */
typedef struct forge_events {
    void* host;
    /* The id of an event name ("app.tick"), >= 0. Any thread. */
    int32_t (*intern)(void* host, const char* name, size_t len);
    /* Whether a plugin subscribed to it: skip building costly arguments. Any thread. */
    bool (*wanted)(void* host, int32_t event);
    /* Delivers it now, to its subscribers in load order, until one returns
     * non-zero (handled): that result, or 0. Main thread only (elsewhere it is
     * posted, and 0 returned). A plugin already running (it called the library
     * that sends) is skipped. */
    int32_t (*send)(void* host, int32_t event, const forge_value* args, size_t count);
    /* Queues it for every subscriber, delivered on the main thread by the
     * host's next pump. Any thread. */
    void (*post)(void* host, int32_t event, const forge_value* args, size_t count);
    /* `wake(ctx)` is called after each post, from the posting thread: an event
     * loop that sleeps can wake up and pump. One waker; null to remove. */
    void (*set_waker)(void* host, void (*wake)(void* ctx), void* ctx);
} forge_events;

typedef struct forge_registrar {
    uint32_t abi_version;
    void* host;
    const forge_events* events; /* valid as long as the library is loaded */
    /* Returns a service id, or -1 if the name is taken or invalid. On failure
     * the host does not take ownership of `instance`. */
    int32_t (*add_service)(void* host, const char* name, void* instance, void (*destroy)(void* instance));
    /* Returns 0 on success, -1 on error. The signature is copied. */
    int32_t (*add_method)(void* host, int32_t service, const char* name, const forge_signature* signature,
                          forge_method_fn fn);
} forge_registrar;

/* Returns 0 on success. */
typedef int32_t (*forge_library_init_fn)(const forge_registrar* registrar);

#if defined(_WIN32) || defined(__CYGWIN__)
#define FORGE_EXPORT __declspec(dllexport)
#else
#define FORGE_EXPORT __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
}
#endif

#endif /* FORGE_ABI_H */
