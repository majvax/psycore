/*
 * Forge native plugins: the C ABI between a Forge host and a plugin written
 * as a shared library (.dll / .so / .dylib), loaded by the native backend
 * (FORGE_BACKEND_NATIVE, Config::native_plugins). docs/native.md.
 *
 * A native plugin is NOT sandboxed: it runs in the host's process with the
 * host's rights. Its service calls go through the kernel, which checks them
 * (permissions, threads, types, limits) as it does for any plugin, but
 * nothing stops its code from doing anything else. Limits on memory and time
 * are not enforced. That is why the host has to turn the backend on, and why
 * by default only packages signed by a trusted key load.
 *
 * The library exports
 *
 *     int32_t forge_plugin_init(const forge_plugin_host* host, forge_plugin* plugin);
 *
 * which the host calls once, on the main thread, when it loads the plugin.
 * It fills `plugin` (its instance and hooks) and returns 0; non-zero refuses
 * the load (with host->set_error saying why). `host` stays valid until
 * plugin->destroy is called, after which the library is unloaded.
 *
 * Nothing may throw or unwind across these functions. The C++ SDK
 * (forge/native.hpp) wraps all of it.
 *
 * This header is C99 and depends only on forge/abi.h.
 */
#ifndef FORGE_NATIVE_H
#define FORGE_NATIVE_H

#include <forge/abi.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Bumped on any incompatible change. A plugin built for another version is
 * refused (it checks host->abi_version; the host checks plugin->abi_version). */
#define FORGE_NATIVE_ABI_VERSION 1u
#define FORGE_PLUGIN_INIT_SYMBOL "forge_plugin_init"

/* Log levels (forge::log_level). */
enum {
    FORGE_LOG_TRACE = 0,
    FORGE_LOG_DEBUG = 1,
    FORGE_LOG_INFO = 2,
    FORGE_LOG_WARN = 3,
    FORGE_LOG_ERROR = 4,
};

/* A service call's outcome. Its strings stay valid until the next call
 * through the same host. */
typedef struct forge_result {
    int32_t code; /* 0: success; otherwise FORGE_ERROR_* or the service's own */
    forge_value value; /* success: the result (FORGE_TYPE_VOID for none) */
    forge_str error; /* failure: why */
} forge_result;

/* Where a task's outcome goes (forge_plugin::run_task). Call one of them,
 * once; neither: success with no data. Both copy what they are given. */
typedef struct forge_task_out {
    void* ctx;
    void (*set)(void* ctx, const char* data, size_t len);
    void (*fail)(void* ctx, int32_t code, const char* msg, size_t len);
} forge_task_out;

/* What the host gives a plugin. There is one for its main instance (given to
 * forge_plugin_init, used on the main thread) and one per worker thread
 * (given to run_task, used on that thread only). */
typedef struct forge_plugin_host {
    uint32_t abi_version; /* FORGE_NATIVE_ABI_VERSION */
    void* ctx;
    const char* id; /* the plugin's id, null-terminated */
    bool worker; /* a worker's host: only any-thread methods, no events */

    /* The id (>= 0) of method `service`.`method` (null-terminated names), for
     * call and signature; -1 if there is none the plugin may import (its
     * manifest lists the service, and the method's permissions). */
    int32_t (*method)(void* ctx, const char* service, const char* method);
    /* Method `method`'s signature: its params' and result's types (structured
     * ones are passed FORGE_TYPE_ENCODED). Valid while the plugin is loaded. */
    const forge_signature* (*signature)(void* ctx, int32_t method);
    /* Calls method `method` with `args`; its outcome in *out. */
    void (*call)(void* ctx, int32_t method, const forge_value* args, size_t count, forge_result* out);

    /* Writes `msg` to the host's log, as the plugin's. */
    void (*log)(void* ctx, int32_t level, const char* msg, size_t len);
    /* Why the hook (or forge_plugin_init) about to return non-zero failed.
     * Copied. */
    void (*set_error)(void* ctx, const char* msg, size_t len);

    /* The id (>= 0) of a subscription to declared event `event`: the plugin's
     * on_event gets it with the event's arguments. -1 if it may not
     * (last_error says why). Main instance only. */
    int32_t (*subscribe)(void* ctx, const char* event, size_t len);
    void (*unsubscribe)(void* ctx, int32_t subscription);
    /* Posts event `event` (declared, and in the manifest's
     * integration.events.emit) with `args`, matching its declaration: 0, or a
     * FORGE_ERROR_* code (last_error says why). Main instance only. */
    int32_t (*emit)(void* ctx, const char* event, size_t len, const forge_value* args, size_t count);

    /* Runs task `task` ([A-Za-z0-9_], as the plugin's run_task knows it) with
     * `args` (any bytes) on a worker: its id (> 0), whose outcome comes to
     * the plugin's complete on the main thread. -1 if it cannot (last_error).
     * Main instance only. */
    int64_t (*spawn)(void* ctx, const char* task, size_t task_len, const char* args, size_t args_len);

    /* Whether the plugin holds permission `permission` now. */
    bool (*holds)(void* ctx, const char* permission, size_t len);
    /* Asks for a permission its manifest lists: the request's id (> 0),
     * answered through the plugin's answer; -1 if it cannot (last_error).
     * Main instance only. */
    int64_t (*request)(void* ctx, const char* permission, size_t len);

    /* Why the last subscribe, emit, spawn or request failed. Valid until the
     * next of them. */
    forge_str (*last_error)(void* ctx);
} forge_plugin_host;

/* A task's outcome, for forge_plugin::complete. */
typedef struct forge_task_result {
    bool ok;
    int32_t code; /* !ok: a FORGE_ERROR_* code, or the plugin's own */
    forge_str data; /* ok: what the task set; otherwise why it failed */
} forge_task_result;

/* What a plugin gives the host. Every function may be null except destroy;
 * each gets `instance` first. On the main thread unless said otherwise. */
typedef struct forge_plugin {
    uint32_t abi_version; /* FORGE_NATIVE_ABI_VERSION */
    void* instance;
    /* Calls hook `name` (on_load, on_unload, any the host calls): 1 if the
     * plugin has it, its result (0: success) in *result; 0 if it has none. */
    int32_t (*hook)(void* instance, const char* name, size_t len, int32_t* result);
    /* An event for subscription `subscription`; its args match the event's
     * declaration. Non-zero: handled (a sent event goes no further). */
    int32_t (*on_event)(void* instance, int32_t subscription, const forge_value* args, size_t count);
    /* Runs task `task` on a worker thread, through that worker's `host`:
     * concurrently with the main instance and with other workers. */
    void (*run_task)(void* instance, const forge_plugin_host* host, const char* task, size_t task_len,
                     const char* args, size_t args_len, forge_task_out* out);
    /* How task `task` (an id spawn returned) ended. */
    void (*complete)(void* instance, int64_t task, const forge_task_result* result);
    /* The answer to permission request `request`. */
    void (*answer)(void* instance, int64_t request, bool granted);
    /* Destroys the instance, after on_unload and once every worker is done
     * with it. The library is unloaded after. */
    void (*destroy)(void* instance);
} forge_plugin;

typedef int32_t (*forge_plugin_init_fn)(const forge_plugin_host* host, forge_plugin* plugin);

#ifdef __cplusplus
}
#endif

#endif /* FORGE_NATIVE_H */
