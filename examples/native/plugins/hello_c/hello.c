/* A native plugin in C, on the bare ABI (forge/native.h): no SDK. Any
 * language that can export a C function can do the same. */
#include <forge/native.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct hello {
    const forge_plugin_host* host;
    int32_t text; /* canvas.text's id */
    int32_t frame; /* canvas.frame's */
} hello;

static void say(hello* self, const char* line)
{
    forge_value arg;
    forge_result result;
    arg.type = FORGE_TYPE_STR;
    arg.as.str.data = line;
    arg.as.str.len = strlen(line);
    self->host->call(self->host->ctx, self->text, &arg, 1, &result);
}

static int32_t hook(void* instance, const char* name, size_t len, int32_t* result)
{
    hello* self = (hello*)instance;
    if (len == 7 && memcmp(name, "on_load", 7) == 0) {
        /* Declared by example.particles' manifest: every plugin is loaded
         * when on_load runs. */
        if (self->host->subscribe(self->host->ctx, "particles.burst", 15) < 0) {
            const forge_str why = self->host->last_error(self->host->ctx);
            self->host->set_error(self->host->ctx, why.data, why.len);
            *result = 1;
            return 1;
        }
        say(self, "hello from C");
        *result = 0;
        return 1;
    }
    return 0; /* no such hook */
}

/* particles.burst(count): when it comes, and on which frame. */
static int32_t on_event(void* instance, int32_t subscription, const forge_value* args, size_t count)
{
    hello* self = (hello*)instance;
    forge_result frame;
    char line[96];
    (void)subscription;
    if (count != 1 || args[0].type != FORGE_TYPE_I64) {
        return 0;
    }
    self->host->call(self->host->ctx, self->frame, NULL, 0, &frame);
    snprintf(line, sizeof line, "C saw a burst of %lld particles at frame %lld", (long long)args[0].as.i64,
             frame.code == 0 ? (long long)frame.value.as.i64 : -1LL);
    say(self, line);
    return 0;
}

static void destroy(void* instance)
{
    free(instance);
}

FORGE_EXPORT int32_t forge_plugin_init(const forge_plugin_host* host, forge_plugin* plugin)
{
    hello* self;
    if (host->abi_version != FORGE_NATIVE_ABI_VERSION) {
        return 1;
    }
    self = (hello*)calloc(1, sizeof *self);
    if (self == NULL) {
        return 1;
    }
    self->host = host;
    self->text = host->method(host->ctx, "canvas", "text");
    self->frame = host->method(host->ctx, "canvas", "frame");
    if (self->text < 0 || self->frame < 0) {
        static const char why[] = "it may not call canvas.text or canvas.frame";
        host->set_error(host->ctx, why, sizeof why - 1);
        free(self);
        return 1;
    }
    memset(plugin, 0, sizeof *plugin);
    plugin->abi_version = FORGE_NATIVE_ABI_VERSION;
    plugin->instance = self;
    plugin->hook = hook;
    plugin->on_event = on_event;
    plugin->destroy = destroy;
    return 0;
}
