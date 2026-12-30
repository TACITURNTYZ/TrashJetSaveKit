#include "api.hpp"
#include "storage.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <cstdarg>
#include <cwchar>
#include <functional>
#include <mutex>

namespace api
{
    namespace
    {
        HMODULE g_ue4ss = nullptr;
        bool g_ready = false;
        std::wstring g_missing;

        // ---- symbol typedefs ----
        // MSVC x64 member functions that return non-scalar types (std::wstring, large structs)
        // receive the hidden return pointer in RDX and `this` in RCX, while free functions put the
        // hidden return pointer in RCX.  Call those exports through a pointer-to-member so the
        // compiler emits the correct register layout.
        struct MemberCallStub
        {
            std::wstring get_full_name(void* self) const;
            std::wstring get_name() const;
            TransformRaw get_transform() const;
            void export_text_item(FString& value_str, const void* value, const void* default_value, void* owner_object, int port_flags, void* error_text) const;
        };
        using PmfGetFullName = std::wstring (MemberCallStub::*)(void*) const;
        using PmfGetName = std::wstring (MemberCallStub::*)() const;
        using PmfGetTransform = TransformRaw (MemberCallStub::*)() const;
        using PmfExportTextItem = void (MemberCallStub::*)(FString&, const void*, const void*, void*, int, void*) const;

        using FindAllFn = void (*)(const wchar_t*, std::vector<void*>&);
        using FindObject4Fn = void* (*)(const wchar_t*, const wchar_t*, int, int);
        using GetWorldFn = void* (*)(void*);
        using IsAFn = bool (*)(void*, void*);
        void* p_get_full_name = nullptr;
        void* p_get_name = nullptr;
        using GetPropertyFn = void* (*)(void*, const wchar_t*);
        using GetValuePtrFn = void* (*)(void*, const wchar_t*);
        using GetOffsetFn = int (*)(void*);
        using GetClassFn = void* (*)(void*);
        using ImportTextFn = const wchar_t* (*)(void*, const wchar_t*, void*, void*, int, void*);
        using FStringCtorFn = void (*)(FString*);
        using FStringDtorFn = void (*)(FString*);
        using GetFunctionFn = void* (*)(void*, const wchar_t*);
        using ProcessEventFn = void (*)(void*, void*, void*);
        using GetParmsSizeFn = uint16_t* (*)(void*);
        void* p_get_transform = nullptr;
        using BeginDeferredFn = void* (*)(const void*, void*, const void*, int, void*);
        using FinishSpawningFn = void* (*)(void*, const void*);
        using DestroyActorFn = void (*)(void*);
        using RegisterTickFn = void (*)(std::function<void(void*, float)>);

        FindAllFn p_find_all = nullptr;
        FindObject4Fn p_find_object4 = nullptr;
        GetWorldFn p_get_world = nullptr;
        IsAFn p_is_a = nullptr;
        GetPropertyFn p_get_property = nullptr;
        GetValuePtrFn p_get_value_ptr = nullptr;
        GetOffsetFn p_get_offset = nullptr;
        GetClassFn p_get_class_private = nullptr;
        void* p_export_text_item = nullptr;
        ImportTextFn p_import_text = nullptr;
        FStringCtorFn p_fstring_ctor = nullptr;
        FStringDtorFn p_fstring_dtor = nullptr;
        GetFunctionFn p_get_function = nullptr;
        ProcessEventFn p_process_event = nullptr;
        GetParmsSizeFn p_get_parms_size = nullptr;
        BeginDeferredFn p_begin_deferred = nullptr;
        FinishSpawningFn p_finish_spawning = nullptr;
        DestroyActorFn p_destroy_actor = nullptr;
        RegisterTickFn p_register_tick = nullptr;

        template <typename T>
        bool resolve(T& out, const wchar_t* name, bool core = true)
        {
            FARPROC proc = GetProcAddress(g_ue4ss, storage::to_utf8(name).c_str());
            if (!proc)
            {
                if (core)
                {
                    if (!g_missing.empty()) g_missing += L", ";
                    g_missing += name;
                }
                out = nullptr;
                return false;
            }
            out = reinterpret_cast<T>(proc);
            return true;
        }
    }

    bool init()
    {
        static std::once_flag once;
        static bool result = false;
        std::call_once(once, []() {
            g_ue4ss = GetModuleHandleW(L"UE4SS.dll");
            if (!g_ue4ss)
            {
                g_missing = L"UE4SS.dll not loaded";
                storage::log_line(L"[api] UE4SS.dll is not loaded in this process");
                result = false;
                return;
            }

            bool ok = true;
            ok &= resolve(p_find_all, L"?FindAllOf@UObjectGlobals@Unreal@RC@@YAXPEB_WAEAV?$vector@PEAVUObject@Unreal@RC@@V?$allocator@PEAVUObject@Unreal@RC@@@std@@@std@@@Z");
            ok &= resolve(p_find_object4, L"?FindObject@UObjectGlobals@Unreal@RC@@YAPEAVUObject@23@PEB_W0HH@Z");
            ok &= resolve(p_get_world, L"?GetWorld@UObject@Unreal@RC@@QEBAPEAVUWorld@23@XZ");
            ok &= resolve(p_is_a, L"?IsA@UObjectBase@Unreal@RC@@QEBA_NPEAVUClass@23@@Z");
            resolve(p_get_class_private, L"?GetClassPrivate@UObjectBase@Unreal@RC@@QEAAAEAPEAVUClass@23@XZ", false);
            resolve(p_get_full_name, L"?GetFullName@UObject@Unreal@RC@@QEBA?AV?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@std@@PEAV123@@Z", false);
            resolve(p_get_name, L"?GetName@UObject@Unreal@RC@@QEBA?AV?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@std@@XZ", false);
            ok &= resolve(p_get_property, L"?GetPropertyByNameInChain@UObject@Unreal@RC@@QEAAPEAVFProperty@23@PEB_W@Z");
            resolve(p_get_value_ptr, L"?GetValuePtrByPropertyNameInChain@UObject@Unreal@RC@@QEAAPEAXPEB_W@Z", false);
            ok &= resolve(p_get_offset, L"?GetOffset_ForInternal@FProperty@Unreal@RC@@QEBAHXZ");
            ok &= resolve(p_export_text_item, L"?ExportTextItem@FProperty@Unreal@RC@@QEAAXAEAVFString@23@PEBX1PEAVUObject@23@H2@Z");
            ok &= resolve(p_import_text, L"?ImportText_InContainer@FProperty@Unreal@RC@@QEBAPEB_WPEB_WPEAXPEAVUObject@23@HPEAVFOutputDevice@23@@Z");
            ok &= resolve(p_fstring_ctor, L"??0FString@Unreal@RC@@QEAA@XZ");
            ok &= resolve(p_fstring_dtor, L"??1FString@Unreal@RC@@QEAA@XZ");
            ok &= resolve(p_get_function, L"?GetFunctionByNameInChain@UObject@Unreal@RC@@QEAAPEAVUFunction@23@PEB_W@Z");
            ok &= resolve(p_process_event, L"?ProcessEvent@UObject@Unreal@RC@@QEAAXPEAVUFunction@23@PEAX@Z");
            ok &= resolve(p_get_parms_size, L"?GetParmsSize@UFunction@Unreal@RC@@QEAAAEAGXZ");
            resolve(p_get_transform, L"?GetTransform@AActor@Unreal@RC@@QEAA?AUFTransform@23@XZ", false);
            resolve(p_begin_deferred, L"?BeginDeferredActorSpawnFromClass@UGameplayStatics@Unreal@RC@@SAPEAVAActor@23@PEBVUObject@23@PEAVUClass@23@AEBUFTransform@23@W4ESpawnActorCollisionHandlingMethod@23@PEAV423@@Z", false);
            resolve(p_finish_spawning, L"?FinishSpawningActor@UGameplayStatics@Unreal@RC@@SAPEAVAActor@23@PEAV423@AEBUFTransform@23@@Z", false);
            resolve(p_destroy_actor, L"?K2_DestroyActor@AActor@Unreal@RC@@QEAAXXZ", false);
            resolve(p_register_tick, L"?RegisterEngineTickPostCallback@Hook@Unreal@RC@@YAXV?$function@$$A6AXPEAVUEngine@Unreal@RC@@M@Z@std@@@Z", false);

            g_ready = ok;
            result = ok;
            if (!ok)
            {
                storage::log_line(L"[api] failed to resolve: " + g_missing);
            }
            else
            {
                storage::log_line(L"[api] core UE4SS symbols resolved");
            }
        });
        return result;
    }

    bool ready() { return g_ready; }
    const std::wstring& missing_symbols() { return g_missing; }

    std::vector<void*> find_all(const wchar_t* class_name)
    {
        std::vector<void*> out;
        if (!p_find_all || !class_name) return out;
        try
        {
            p_find_all(class_name, out);
        }
        catch (...)
        {
        }
        return out;
    }

    void* find_object_path(const wchar_t* path)
    {
        if (!p_find_object4 || !path) return nullptr;
        return p_find_object4(nullptr, path, 0, 0);
    }

    void* world_of(void* obj)
    {
        if (!p_get_world || !obj) return nullptr;
        return p_get_world(obj);
    }

    bool is_a(void* obj, void* uclass)
    {
        if (!p_is_a || !obj || !uclass) return false;
        return p_is_a(obj, uclass);
    }

    void* class_of(void* obj)
    {
        // GetClassPrivate returns UClass*& (a reference): the ABI hands back the
        // address of the ClassPrivate slot, so dereference it once.
        if (!p_get_class_private || !obj) return nullptr;
        void** slot = reinterpret_cast<void**>(p_get_class_private(obj));
        return (slot && *slot) ? *slot : nullptr;
    }

    std::wstring full_name(void* obj)
    {
        if (!p_get_full_name || !obj) return L"";
        PmfGetFullName pmf = *reinterpret_cast<PmfGetFullName*>(&p_get_full_name);
        return (reinterpret_cast<const MemberCallStub*>(obj)->*pmf)(nullptr);
    }

    std::wstring name_of(void* obj)
    {
        if (!p_get_name || !obj) return L"";
        PmfGetName pmf = *reinterpret_cast<PmfGetName*>(&p_get_name);
        return (reinterpret_cast<const MemberCallStub*>(obj)->*pmf)();
    }

    void* get_property(void* obj, const wchar_t* prop_name)
    {
        if (!p_get_property || !obj || !prop_name) return nullptr;
        return p_get_property(obj, prop_name);
    }

    void* get_value_ptr(void* obj, const wchar_t* prop_name)
    {
        if (!p_get_value_ptr || !obj || !prop_name) return nullptr;
        return p_get_value_ptr(obj, prop_name);
    }

    int property_offset(void* fprop)
    {
        if (!p_get_offset || !fprop) return -1;
        return p_get_offset(fprop);
    }

    bool export_property(void* obj, const wchar_t* prop_name, std::wstring& out)
    {
        if (!p_export_text_item || !p_fstring_ctor || !p_fstring_dtor || !p_get_offset || !obj || !prop_name)
            return false;
        void* prop = get_property(obj, prop_name);
        if (!prop)
            return false;
        int offset = p_get_offset(prop);
        if (offset < 0)
            return false;
        // NOTE: UE4SS's ExportText_InContainer wrapper adds the property offset to
        // DefaultValue without checking it for null, so passing nullptr crashes.
        // Call the FProperty::ExportTextItem vtable thunk directly with the
        // already-offset value pointer (the same thing UE itself does per property).
        const void* value = reinterpret_cast<const uint8_t*>(obj) + offset;
        PmfExportTextItem pmf = *reinterpret_cast<PmfExportTextItem*>(&p_export_text_item);
        FString str{};
        p_fstring_ctor(&str);
        bool ok = false;
        try
        {
            (reinterpret_cast<const MemberCallStub*>(prop)->*pmf)(str, value, nullptr, obj, 0, nullptr);
            ok = str.Data != nullptr;
        }
        catch (...)
        {
            ok = false;
        }
        if (ok)
        {
            if (str.Data && str.Num > 0)
                out.assign(str.Data, static_cast<size_t>(str.Num - 1));
            else if (str.Data)
                out.assign(str.Data);
            else
                out.clear();
        }
        p_fstring_dtor(&str);
        return ok;
    }

    bool import_property(void* obj, const wchar_t* prop_name, const std::wstring& text)
    {
        if (!p_import_text || !obj || !prop_name)
            return false;
        void* prop = get_property(obj, prop_name);
        if (!prop)
            return false;
        const wchar_t* end = p_import_text(prop, text.c_str(), obj, obj, 0, nullptr);
        return end != nullptr;
    }

    void* get_function(void* obj, const wchar_t* func_name)
    {
        if (!p_get_function || !obj || !func_name) return nullptr;
        return p_get_function(obj, func_name);
    }

    void process_event(void* obj, void* ufunc, void* parms)
    {
        if (!p_process_event || !obj || !ufunc) return;
        p_process_event(obj, ufunc, parms);
    }

    uint16_t function_parms_size(void* ufunc)
    {
        if (!p_get_parms_size || !ufunc) return 0;
        uint16_t* p = p_get_parms_size(ufunc);
        return p ? *p : 0;
    }

    TransformRaw actor_get_transform(void* actor)
    {
        TransformRaw out{};
        if (!p_get_transform || !actor) return out;
        PmfGetTransform pmf = *reinterpret_cast<PmfGetTransform*>(&p_get_transform);
        return (reinterpret_cast<const MemberCallStub*>(actor)->*pmf)();
    }

    void* begin_deferred_spawn(void* world_ctx, void* actor_class, const TransformRaw& transform, int collision_handling, void* owner)
    {
        if (!p_begin_deferred || !world_ctx || !actor_class) return nullptr;
        return p_begin_deferred(world_ctx, actor_class, &transform, collision_handling, owner);
    }

    void* finish_spawning_actor(void* actor, const TransformRaw& transform)
    {
        if (!p_finish_spawning || !actor) return nullptr;
        return p_finish_spawning(actor, &transform);
    }

    void destroy_actor(void* actor)
    {
        if (!p_destroy_actor || !actor) return;
        p_destroy_actor(actor);
    }

    bool register_tick_callback(void* std_function_ptr)
    {
        if (!p_register_tick || !std_function_ptr) return false;
        try
        {
            p_register_tick(*reinterpret_cast<std::function<void(void*, float)>*>(std_function_ptr));
            return true;
        }
        catch (...)
        {
            return false;
        }
    }

    bool spawn_support_ok()
    {
        return p_begin_deferred && p_finish_spawning && p_destroy_actor && p_get_transform;
    }

    void log(const wchar_t* fmt, ...)
    {
        wchar_t buf[2048];
        va_list args;
        va_start(args, fmt);
        _vsnwprintf_s(buf, std::size(buf), _TRUNCATE, fmt, args);
        va_end(args);
        storage::log_line(std::wstring(L"[api] ") + buf);
    }

    void log_utf8(const std::string& line)
    {
        storage::log_line(storage::from_utf8(line));
    }
}