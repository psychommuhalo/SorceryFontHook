#pragma once

#include "sfh/runtime_bridge.h"

#include <cstddef>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <utility>

namespace sfh {

struct objc_selector {};

struct objc_method {
    Imp implementation;
    std::string encoding;
};

struct objc_ivar {
    std::ptrdiff_t offset;
    std::string encoding;
};

struct objc_class {
    ObjcClass parent{};
    std::size_t instance_size{};
    bool registered{};
    std::map<Selector, objc_method> methods;
    std::map<std::string, objc_ivar, std::less<>> ivars;
};

namespace test {

struct StubRuntime {
    struct ClassPair {
        objc_class cls;
        objc_class meta;
    };

    // RuntimeApi has no context argument. A test and its worker threads share one runtime.
    inline static StubRuntime* active{};
    StubRuntime* previous = active;
    std::map<std::string, ClassPair, std::less<>> classes;
    std::map<std::string, objc_selector, std::less<>> selectors;
    std::map<ObjcId, ObjcClass> objects;

    StubRuntime() { active = this; }
    ~StubRuntime() { active = previous; }
    StubRuntime(const StubRuntime&) = delete;
    StubRuntime& operator=(const StubRuntime&) = delete;

    ObjcClass object_class(ObjcId object) const {
        const auto it = objects.find(object);
        return it == objects.end() ? nullptr : it->second;
    }

    ObjcClass allocate_class(ObjcClass parent, const char* name) {
        auto [it, inserted] = classes.try_emplace(name);
        if (!inserted) return nullptr;
        auto& [cls, meta] = it->second;
        cls.parent = parent;
        cls.instance_size = parent ? parent->instance_size : sizeof(ObjcId);
        meta.parent = object_class(reinterpret_cast<ObjcId>(parent));
        objects[reinterpret_cast<ObjcId>(&cls)] = &meta;
        return &cls;
    }

    ObjcClass add_class(const char* name, ObjcClass parent = nullptr, std::size_t size = 0) {
        auto cls = allocate_class(parent, name);
        if (!cls) return nullptr;
        if (size) cls->instance_size = size;
        cls->registered = true;
        return cls;
    }

    Selector find_selector(const char* name) {
        const auto it = selectors.find(name);
        return it == selectors.end() ? nullptr : &it->second;
    }

    Selector selector(const char* name) {
        if (auto existing = find_selector(name)) return existing;
        return &selectors[name];
    }

    static ObjcMethod add_method(ObjcClass cls, Selector sel, Imp imp, const char* encoding) {
        auto [it, inserted] = cls->methods.emplace(sel, objc_method{imp, encoding});
        return inserted ? &it->second : nullptr;
    }

    ObjcMethod add_method(ObjcClass cls, const char* name, Imp imp, const char* encoding) {
        return add_method(cls, selector(name), imp, encoding);
    }

    ObjcMethod add_class_method(ObjcClass cls, const char* name, Imp imp, const char* encoding) {
        return add_method(object_class(reinterpret_cast<ObjcId>(cls)), name, imp, encoding);
    }

    static ObjcIvar add_ivar(ObjcClass cls, const char* name, std::ptrdiff_t offset,
                             const char* encoding = "@") {
        auto [it, inserted] = cls->ivars.emplace(name, objc_ivar{offset, encoding});
        return inserted ? &it->second : nullptr;
    }

    static ObjcMethod find_method(ObjcClass cls, Selector sel) {
        for (; cls; cls = cls->parent) {
            const auto it = cls->methods.find(sel);
            if (it != cls->methods.end()) return &it->second;
        }
        return nullptr;
    }

    static Imp lookup(ObjcClass cls, Selector sel) {
        const auto method = find_method(cls, sel);
        return method ? method->implementation : nullptr;
    }

    RuntimeApi api() const {
        RuntimeApi result{};
        result.objc_getClass = [](const char* name) -> ObjcClass {
            const auto it = active->classes.find(name);
            if (it == active->classes.end() || !it->second.cls.registered) return nullptr;
            return &it->second.cls;
        };
        result.sel_registerName = [](const char* name) { return active->selector(name); };
        result.class_getInstanceMethod = &find_method;
        result.class_getSuperclass = [](ObjcClass cls) { return cls->parent; };
        result.method_getImplementation = [](ObjcMethod method) { return method->implementation; };
        result.method_getTypeEncoding = [](ObjcMethod method) { return method->encoding.c_str(); };
        result.method_setImplementation = [](ObjcMethod method, Imp replacement) {
            return std::exchange(method->implementation, replacement);
        };
        result.object_getClass = [](ObjcId object) { return active->object_class(object); };
        result.class_getInstanceVariable = [](ObjcClass cls, const char* name) -> ObjcIvar {
            for (; cls; cls = cls->parent) {
                const auto it = cls->ivars.find(name);
                if (it != cls->ivars.end()) return &it->second;
            }
            return nullptr;
        };
        result.ivar_getOffset = [](ObjcIvar ivar) { return ivar->offset; };
        result.ivar_getTypeEncoding = [](ObjcIvar ivar) { return ivar->encoding.c_str(); };
        result.object_getIvar = [](ObjcId object, ObjcIvar ivar) {
            ObjcId value;
            std::memcpy(&value, reinterpret_cast<const std::byte*>(object) + ivar->offset, sizeof(value));
            return value;
        };
        result.class_getInstanceSize = [](ObjcClass cls) { return cls->instance_size; };
        result.objc_msg_lookup = [](ObjcId object, Selector sel) {
            return lookup(active->object_class(object), sel);
        };
        result.objc_msg_lookup_super = [](ObjcSuper* receiver, Selector sel) {
            return lookup(receiver->super_class, sel);
        };
        result.objc_allocateClassPair = [](ObjcClass parent, const char* name, std::size_t) {
            return active->allocate_class(parent, name);
        };
        result.class_addMethod = [](ObjcClass cls, Selector sel, Imp imp, const char* encoding) -> ObjcBool {
            return add_method(cls, sel, imp, encoding) != nullptr;
        };
        result.objc_registerClassPair = [](ObjcClass cls) { cls->registered = true; };
        result.objc_disposeClassPair = [](ObjcClass cls) {
            active->objects.erase(reinterpret_cast<ObjcId>(cls));
            std::erase_if(active->classes, [cls](const auto& entry) { return &entry.second.cls == cls; });
        };
        return result;
    }
};

} // namespace test
} // namespace sfh
