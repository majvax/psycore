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
 * Libraries call plugins back through events (forge_events). An event is
 * declared first (forge_registrar::add_event: its name and the types of its
 * arguments), and every send or post is checked against that declaration.
 * Plugins subscribe to the declared events they want ("app.tick"); an event
 * nobody subscribed to costs a lookup in an array.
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
#define FORGE_ABI_VERSION 5u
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
    FORGE_TYPE_BYTES = 7, /* a type (not a forge_value type): arbitrary bytes */
    /* forge_value only: an encoded value (docs/encoding.md) of the structured
     * type (or bytes) the signature says, in as.str. */
    FORGE_TYPE_ENCODED = 8,
};

/* Error codes (forge_call::fail): what kind of failure, for plugins to tell
 * them apart. Services may use their own from FORGE_ERROR_USER up. */
enum {
    FORGE_ERROR_FAILED = 1, /* the service failed (an exception...) */
    FORGE_ERROR_DENIED = 2, /* the caller may not do this */
    FORGE_ERROR_INVALID_ARGUMENT = 3, /* the call does not fit the method */
    FORGE_ERROR_NOT_FOUND = 4,
    FORGE_ERROR_USER = 1000,
};

/* Type references (in signatures, records, lists...) are FORGE_TYPE_I32 to
 * FORGE_TYPE_BYTES, or structured types from forge_registrar::add_type, which
 * are >= FORGE_TYPE_FIRST_STRUCTURED. Parameters and results of a structured
 * type (or bytes) are passed as FORGE_TYPE_ENCODED values. */
#define FORGE_TYPE_FIRST_STRUCTURED 64u

/* Structured types. */
enum {
    FORGE_KIND_LIST = 1, /* of element */
    FORGE_KIND_OPTION = 2, /* of element */
    FORGE_KIND_RECORD = 3, /* named, with fields (at least one) */
};

typedef struct forge_field {
    const char* name;
    uint32_t type;
} forge_field;

typedef struct forge_type_desc {
    uint8_t kind; /* FORGE_KIND_* */
    const char* name; /* records */
    uint32_t element; /* lists, options */
    const forge_field* fields; /* records */
    uint32_t field_count;
} forge_type_desc;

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
    /* Callable from plugins' workers only: it blocks (the network, a disk),
     * so a call from a plugin's main instance gets an error telling it to
     * call it from a task. Implies FORGE_METHOD_ANY_THREAD. */
    FORGE_METHOD_WORKER_ONLY = 2u,
};

/* Event flags (forge_registrar::add_event). */
enum {
    /* Plugins may emit it, though it is the host's (or a library's): those
     * whose manifest lists it in integration.events.emit, and that hold its
     * permissions. Without it, only the host and libraries send it. Hosts
     * before this flag refuse the event. */
    FORGE_EVENT_PLUGINS_EMIT = 1u,
};

typedef struct forge_signature {
    const uint32_t* params; /* a type reference per parameter */
    const char* const* param_names; /* for generated bindings; may be null */
    uint32_t param_count;
    uint32_t result; /* a type reference, or FORGE_TYPE_VOID */
    uint32_t flags; /* FORGE_METHOD_* for a method, FORGE_EVENT_* for an event */
    /* The permissions a plugin needs (all of them) to call the method, or to
     * get the event: full names ("user.write", "networking"), each declared
     * (forge_registrar::declare_permission) or one of the service's own
     * ("<service>.<scope>", declared by using it). May be null if
     * permission_count is 0. */
    const char* const* permissions;
    uint32_t permission_count;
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
    /* The result, for a str or encoded result (copied). */
    void (*return_str)(void* ctx, const char* data, size_t len);
    /* Fails the call with a FORGE_ERROR_* code (or one of the service's own)
     * and a message (copied). */
    void (*fail)(void* ctx, int32_t code, const char* msg, size_t len);
    /* The arguments the caller's manifest gives permission `permission`
     * ([permissions.<name>]), as JSON text in *json (valid during the call):
     * its length, or 0 (and *json null) if it gives none. May be null. */
    size_t (*permission_arguments)(void* ctx, const char* permission, size_t len, const char** json);
} forge_call;

/* Must not throw / unwind. Report errors with call->fail. */
typedef void (*forge_method_fn)(void* instance, forge_call* call);

/* Events, from libraries (and the host) to plugins. Ids come from `intern`
 * (the same name gives the same id, in every library); values are copied
 * before `post` returns, and only read during `send`. An event must have been
 * declared (forge_registrar::add_event), and its values must match the
 * declaration (structured ones as FORGE_TYPE_ENCODED): otherwise it is
 * refused, and the host logs why. */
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
    /* Registers a structured type (its element and field types first) and
     * returns its reference, or 0 on error (invalid, or another record of
     * that name). The same type registered again gets the same reference. */
    uint32_t (*add_type)(void* host, const forge_type_desc* desc);
    /* Declares an event: its name (segments of [A-Za-z_][A-Za-z0-9_]* joined
     * by dots, such as "app.tick", at most 128 bytes) and its parameters
     * (`signature`: params and param_names; result FORGE_TYPE_VOID, flags 0).
     * Declaring it again with the same parameters is accepted (libraries may
     * share an event). Returns 0, or -1 if it is invalid or was declared with
     * other parameters. The signature is copied. */
    int32_t (*add_event)(void* host, const char* name, const forge_signature* signature);
    /* Declares a permission: its name ([a-z0-9_] segments joined by dots, at
     * most 128 bytes: "networking") and what it gives, for the user
     * ("Access the network"). Declaring it again is accepted (the first
     * description stays). Returns 0, or -1 if the name is invalid. */
    int32_t (*declare_permission)(void* host, const char* name, const char* description);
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
