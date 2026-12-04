/*
 * Forge C ABI: the only contract between the Forge host and native libraries.
 *
 * A library is a shared object (.dll / .so) exporting:
 *
 *     int32_t forge_library_init(const forge_registrar* registrar);
 *
 * During init it registers services (named objects) and their methods, each
 * with a signature. The host exposes every method to WASM plugins as a typed
 * import `<service>.<method>`, so wrong calls are rejected when a plugin loads.
 */
#ifndef FORGE_ABI_H
#define FORGE_ABI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FORGE_ABI_VERSION 2u
#define FORGE_LIBRARY_INIT_SYMBOL "forge_library_init"

/* Value types. I32..STR double as indices (+1) of forge::value's variant. */
enum {
    FORGE_TYPE_VOID = 0, /* results only */
    FORGE_TYPE_I32 = 1,
    FORGE_TYPE_I64 = 2,
    FORGE_TYPE_F64 = 3,
    FORGE_TYPE_BOOL = 4,
    FORGE_TYPE_STR = 5,  /* UTF-8, not null-terminated */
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

typedef struct forge_signature {
    const uint8_t* params;          /* FORGE_TYPE_* per parameter */
    const char* const* param_names; /* for generated bindings */
    uint32_t param_count;
    uint8_t result; /* FORGE_TYPE_* */
} forge_signature;

/* One method invocation. Arguments already match the signature: for
 * FORGE_TYPE_ARGS they are the variadic values. Strings in `args` are only
 * valid during the call. */
typedef struct forge_call {
    const char* caller; /* name of the calling plugin */
    const forge_value* args;
    size_t arg_count;
    forge_value result; /* set by the method for scalar results */
    void* ctx;
    void (*return_str)(void* ctx, const char* data, size_t len); /* copied */
    void (*fail)(void* ctx, const char* msg, size_t len);        /* copied */
} forge_call;

/* Must not throw / unwind. Report errors with call->fail. */
typedef void (*forge_method_fn)(void* instance, forge_call* call);

typedef struct forge_registrar {
    uint32_t abi_version;
    void* host;
    /* Returns a service id, or -1 if the name is already taken. */
    int32_t (*add_service)(void* host, const char* name, void* instance,
                           void (*destroy)(void* instance));
    /* Returns 0 on success, -1 on error. The signature is copied. */
    int32_t (*add_method)(void* host, int32_t service, const char* name,
                          const forge_signature* signature, forge_method_fn fn);
} forge_registrar;

typedef int32_t (*forge_library_init_fn)(const forge_registrar* registrar);

#if defined(_WIN32)
#define FORGE_EXPORT __declspec(dllexport)
#else
#define FORGE_EXPORT __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
}
#endif

#endif /* FORGE_ABI_H */
