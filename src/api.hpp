#pragma once
// Dynamic access layer over UE4SS runtime exports. No UE4SS headers are
// included; every symbol is resolved via GetProcAddress at startup.

#include <cstdint>
#include <string>
#include <vector>

namespace api
{
    // Mirrors Unreal::FString from UE4SS: 16 bytes { wchar_t* Data; int32 Num; int32 Max; }.
    struct FString
    {
        wchar_t* Data = nullptr;
        int32_t Num = 0;
        int32_t Max = 0;
    };

    bool init();                     // resolve all symbols; returns true if core APIs are available
    bool ready();
    const std::wstring& missing_symbols();

    // ---- UObject globals ----
    std::vector<void*> find_all(const wchar_t* class_name);
    void* find_object_path(const wchar_t* path); // e.g. L"/Script/TrashJet.TJItem" -> UClass
    void* world_of(void* obj);
    bool is_a(void* obj, void* uclass);
    void* class_of(void* obj); // UClass* of a UObject (via GetClassPrivate)
    std::wstring full_name(void* obj);
    std::wstring name_of(void* obj);

    // ---- Properties ----
    void* get_property(void* obj, const wchar_t* prop_name);          // FProperty*
    void* get_value_ptr(void* obj, const wchar_t* prop_name);
    int property_offset(void* fprop);
    bool export_property(void* obj, const wchar_t* prop_name, std::wstring& out);
    bool import_property(void* obj, const wchar_t* prop_name, const std::wstring& text);

    // ---- Functions ----
    void* get_function(void* obj, const wchar_t* func_name); // UFunction*
    void process_event(void* obj, void* ufunc, void* parms);
    uint16_t function_parms_size(void* ufunc);

    // ---- Direct UE4SS-provided engine wrappers (bypasses ProcessEvent param layout) ----
    struct TransformRaw
    {
        alignas(16) uint8_t bytes[96];
    };
    TransformRaw actor_get_transform(void* actor);
    void* begin_deferred_spawn(void* world_ctx, void* actor_class, const TransformRaw& transform, int collision_handling, void* owner);
    void* finish_spawning_actor(void* actor, const TransformRaw& transform);
    void destroy_actor(void* actor);

    // ---- Tick hook ----
    bool register_tick_callback(void* std_function_ptr);
    bool spawn_support_ok();          // true when spawn/finish/destroy/transform wrappers resolved

    // ---- Logging ----
    void log(const wchar_t* fmt, ...);
    void log_utf8(const std::string& line);
}
