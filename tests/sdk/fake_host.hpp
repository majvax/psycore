// A host without a runtime, for the service SDK's tests: it records what a
// library registers through the C ABI, and calls methods as a host would.
#pragma once

#include <forge/service.hpp>
#include <forge/types.hpp>

#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace forge_test {

struct fake_host {
    struct method {
        std::string name;
        std::vector<forge::type_ref> params;
        std::vector<std::string> names;
        forge::type_ref result;
        uint32_t flags;
        forge_method_fn fn;
        std::vector<std::string> permissions;
    };
    struct service {
        std::string name;
        void* instance;
        void (*destroy)(void*);
        std::vector<method> methods;
    };
    struct event {
        std::string name;
        std::vector<forge::type_ref> params;
        std::vector<std::string> names;
        std::vector<std::string> permissions;
    };
    struct permission {
        std::string name;
        std::string description;
    };
    std::vector<service> services;
    std::vector<event> events;
    std::vector<permission> permissions;
    forge::type_table types;

    ~fake_host()
    {
        for (auto& s : services) {
            s.destroy(s.instance);
        }
    }

    forge_registrar registrar()
    {
        return {FORGE_ABI_VERSION,
                this,
                nullptr,
                [](void* host, const char* name, void* instance, void (*destroy)(void*)) {
                    auto& self = *static_cast<fake_host*>(host);
                    for (const auto& s : self.services) {
                        if (s.name == name) {
                            return -1;
                        }
                    }
                    self.services.push_back({name, instance, destroy, {}});
                    return static_cast<int32_t>(self.services.size() - 1);
                },
                [](void* host, int32_t svc, const char* name, const forge_signature* sig, forge_method_fn fn) {
                    auto& self = *static_cast<fake_host*>(host);
                    method m{name, {sig->params, sig->params + sig->param_count}, {}, sig->result, sig->flags, fn, {}};
                    for (uint32_t i = 0; i < sig->param_count; ++i) {
                        m.names.emplace_back(sig->param_names[i]);
                    }
                    for (uint32_t i = 0; i < sig->permission_count; ++i) {
                        m.permissions.emplace_back(sig->permissions[i]);
                    }
                    self.services[static_cast<size_t>(svc)].methods.push_back(std::move(m));
                    return 0;
                },
                [](void* host, const forge_type_desc* d) -> uint32_t {
                    auto& self = *static_cast<fake_host*>(host);
                    try {
                        switch (d->kind) {
                        case FORGE_KIND_LIST: return self.types.add_list(d->element);
                        case FORGE_KIND_OPTION: return self.types.add_option(d->element);
                        default: {
                            std::vector<forge::field> fields;
                            for (uint32_t i = 0; i < d->field_count; ++i) {
                                fields.push_back({d->fields[i].name, d->fields[i].type});
                            }
                            return self.types.add_record(d->name, std::move(fields));
                        }
                        }
                    } catch (const forge::type_error&) {
                        return 0;
                    }
                },
                [](void* host, const char* name, const forge_signature* sig) -> int32_t {
                    auto& self = *static_cast<fake_host*>(host);
                    event e{name, {sig->params, sig->params + sig->param_count}, {}, {}};
                    for (uint32_t i = 0; i < sig->param_count; ++i) {
                        e.names.emplace_back(sig->param_names[i]);
                    }
                    for (uint32_t i = 0; i < sig->permission_count; ++i) {
                        e.permissions.emplace_back(sig->permissions[i]);
                    }
                    self.events.push_back(std::move(e));
                    return 0;
                },
                [](void* host, const char* name, const char* description) -> int32_t {
                    static_cast<fake_host*>(host)->permissions.push_back({name, description});
                    return 0;
                }};
    }

    const method& find(std::string_view s, std::string_view m) const
    {
        for (const auto& svc : services) {
            for (const auto& meth : svc.methods) {
                if (svc.name == s && meth.name == m) {
                    return meth;
                }
            }
        }
        throw std::runtime_error("no such method");
    }

    void* instance(std::string_view s) const
    {
        for (const auto& svc : services) {
            if (svc.name == s) {
                return svc.instance;
            }
        }
        return nullptr;
    }
};

// One call through a thunk, as a host makes it.
struct call_result {
    forge_value value{};
    std::string str;
    std::string error;
    int32_t code = 0;
    bool failed = false;
};

inline call_result invoke(const fake_host& host, std::string_view s, std::string_view m, std::vector<forge_value> args)
{
    call_result out;
    forge_call call{
        "tester",
        args.data(),
        args.size(),
        {},
        &out,
        [](void* ctx, const char* data, size_t len) { static_cast<call_result*>(ctx)->str.assign(data, len); },
        [](void* ctx, int32_t code, const char* msg, size_t len) {
            auto& r = *static_cast<call_result*>(ctx);
            r.failed = true;
            r.code = code;
            r.error.assign(msg, len);
        },
        [](void*, const char* permission, size_t len, const char** json) -> size_t {
            static const std::string networking = R"({"hosts":["example.com"]})";
            if (std::string_view(permission, len) != "networking") {
                *json = nullptr;
                return 0;
            }
            *json = networking.c_str();
            return networking.size();
        }};
    host.find(s, m).fn(host.instance(s), &call);
    out.value = call.result;
    return out;
}

} // namespace forge_test
