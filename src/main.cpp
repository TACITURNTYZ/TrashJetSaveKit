#include "abi.hpp"
#include "api.hpp"
#include "game.hpp"
#include "overlay.hpp"
#include "storage.hpp"

#include <functional>

namespace
{
    std::function<void(void*, float)> g_tick_fn = [](void* engine, float delta) {
        (void)engine;
        game::tick(delta);
    };

    bool g_tick_registered = false;

    class TrashJetSaveKitMod : public RC::CppUserModBase
    {
      public:
        TrashJetSaveKitMod()
        {
            ModName = L"TrashJetSaveKit";
            ModVersion = L"1.0.0";
            ModDescription = L"Local save slots (8 manual + 8 auto) for ALL PASSENGERS BUCKLE UP Demo, lobby-only, host-authoritative";
            ModAuthors = L"TrashJetSaveKit";
            ModIntendedSDKVersion = L"4.0.0";
            storage::log_line(L"[main] TrashJetSaveKit mod constructed");
        }

        ~TrashJetSaveKitMod() override
        {
            storage::log_line(L"[main] TrashJetSaveKit mod destroyed");
        }

        auto on_update() -> void override
        {
            // Runs on UE4SS's event thread; all Unreal work is done in the engine
            // tick callback registered below.
        }

        auto on_unreal_init() -> void override
        {
            storage::log_line(L"[main] on_unreal_init");
            game::init();
            if (!g_tick_registered)
            {
                if (api::register_tick_callback(&g_tick_fn))
                {
                    g_tick_registered = true;
                    storage::log_line(L"[main] engine tick callback registered");
                }
                else
                {
                    storage::log_line(L"[main] register_tick_callback is unavailable; savekit won't run");
                }
            }
            overlay::start();
        }

        auto on_program_start() -> void override
        {
            storage::log_line(L"[main] on_program_start");
        }

        auto on_ui_init() -> void override {}
    };
}

extern "C" __declspec(dllexport) RC::CppUserModBase* start_mod()
{
    return new TrashJetSaveKitMod();
}

extern "C" __declspec(dllexport) void uninstall_mod(RC::CppUserModBase* mod)
{
    delete mod;
}