#pragma once
// D3D11/D3D12 Present hook + Dear ImGui overlay for the save manager panel.

#include <atomic>

namespace overlay
{
    void start();                 // starts the hook-installer thread (call once from the mod)
    bool is_ui_open();            // atomic flag read by the game-thread tick
    void log_startup_state();
}