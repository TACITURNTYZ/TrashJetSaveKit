#pragma once
// Minimal ABI-compatible declaration of RC::CppUserModBase from RE-UE4SS 4.0.0
// (MIT licensed). We avoid pulling in the full UE4SS headers because they
// depend on the private UEPseudo header repository. Only the class layout and
// virtual function order matter for UE4SS's loader.

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

namespace RC
{
    using CharType = wchar_t;
    using StringType = std::basic_string<CharType>;
    using StringViewType = std::basic_string_view<CharType>;

    namespace GUI
    {
        class GUITab;
    }

    namespace LuaMadeSimple
    {
        class Lua;
    }
}

namespace RC
{
    class CppUserModBase
    {
      protected:
        // std::vector<std::shared_ptr<GUI::GUITab>> in the real header (24 bytes on MSVC x64).
        std::vector<std::shared_ptr<void>> GUITabs{};

      public:
        StringType ModName{};
        StringType ModVersion{};
        StringType ModDescription{};
        StringType ModAuthors{};
        StringType ModIntendedSDKVersion{};

        CppUserModBase() = default;
        virtual ~CppUserModBase() = default;

      public:
        virtual auto on_update() -> void {}
        virtual auto on_unreal_init() -> void {}
        virtual auto on_ui_init() -> void {}
        virtual auto on_program_start() -> void {}

        // Deprecated overloads (kept for vtable layout compatibility).
        virtual auto on_lua_start(StringViewType,
                                  LuaMadeSimple::Lua&,
                                  LuaMadeSimple::Lua&,
                                  LuaMadeSimple::Lua&,
                                  std::vector<LuaMadeSimple::Lua*>&) -> void
        {
        }
        virtual auto on_lua_start(LuaMadeSimple::Lua&,
                                  LuaMadeSimple::Lua&,
                                  LuaMadeSimple::Lua&,
                                  std::vector<LuaMadeSimple::Lua*>&) -> void
        {
        }
        virtual auto on_lua_stop(StringViewType,
                                 LuaMadeSimple::Lua&,
                                 LuaMadeSimple::Lua&,
                                 LuaMadeSimple::Lua&,
                                 std::vector<LuaMadeSimple::Lua*>&) -> void
        {
        }
        virtual auto on_lua_stop(LuaMadeSimple::Lua&,
                                 LuaMadeSimple::Lua&,
                                 LuaMadeSimple::Lua&,
                                 std::vector<LuaMadeSimple::Lua*>&) -> void
        {
        }

        virtual auto on_dll_load(StringViewType) -> void {}
        virtual auto render_tab() -> void {}

        virtual auto on_lua_start(StringViewType,
                                  LuaMadeSimple::Lua&,
                                  LuaMadeSimple::Lua&,
                                  LuaMadeSimple::Lua&,
                                  LuaMadeSimple::Lua*) -> void
        {
        }
        virtual auto on_lua_start(LuaMadeSimple::Lua&,
                                  LuaMadeSimple::Lua&,
                                  LuaMadeSimple::Lua&,
                                  LuaMadeSimple::Lua*) -> void
        {
        }
        virtual auto on_lua_stop(StringViewType,
                                 LuaMadeSimple::Lua&,
                                 LuaMadeSimple::Lua&,
                                 LuaMadeSimple::Lua&,
                                 LuaMadeSimple::Lua*) -> void
        {
        }
        virtual auto on_lua_stop(LuaMadeSimple::Lua&,
                                 LuaMadeSimple::Lua&,
                                 LuaMadeSimple::Lua&,
                                 LuaMadeSimple::Lua*) -> void
        {
        }

        virtual auto on_cpp_mods_loaded() -> void {}
    };
}