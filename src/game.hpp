#pragma once
// Game-side logic: locating live objects, taking snapshots, applying snapshots
// and the automatic-save state machine. All functions here must only be called
// from the game thread (engine tick callback).

#include <cstdint>
#include <string>
#include <vector>

#include "nlohmann/json.hpp"

namespace game
{
    enum class MsgKind
    {
        Info = 0,
        Success,
        Error,
    };

    struct Status
    {
        bool api_ok = false;
        bool found = false;        // world/objects located
        bool in_lobby = false;     // Phase == Lobby
        bool gate_open = false;    // bGateOpen
        bool is_host = true;       // bHost (default deny when absent)
        bool busy = false;         // an action is being executed
        int player_count = 1;      // TJPlayerState count in the current world
        int day = 0;
        int cycle = 0;
        int flights_left = 0;
        double money = 0.0;
        double quota = 0.0;
        double quota_earned = 0.0;
        std::wstring phase_text;
        std::wstring reason;       // why saving is blocked (empty if allowed)
        std::wstring last_message; // title + detail (flat, for log / compatibility)
        std::wstring message_title;
        std::wstring message_detail;
        MsgKind message_kind = MsgKind::Info;
        uint64_t message_seq = 0;
        bool auto_save_armed = false;
        bool auto_load_latest = false;
        bool dark_theme = false;   // false = light (white) theme, true = dark theme
        bool infinite_revive = false; // keep RescueLines topped up at 3
        // Where the current in-memory progress came from (last save / load).
        std::wstring source_kind;  // "manual" | "auto" | "backup" | empty
        int source_slot = 0;
        std::wstring source_desc;  // display text for the header
    };

    enum class ActionType
    {
        None = 0,
        SaveManual,        // kind=manual, slot 1..8, display_name
        SaveAuto,          // internal test / manual trigger of auto save
        Load,              // kind=manual|auto, slot 1..8
        DeleteSlot,        // kind=manual|auto, slot -> move to trash
        RenameSlot,        // kind=manual, slot, display_name
        RestoreTrash,      // file=<trash file name>
        DeleteTrashFile,   // file=<trash file name> (permanent)
        ClearTrash,        // move all trash files to permanent delete
        LoadBackup,        // file=<backup file name>
        DeleteBackupFile,  // file=<backup file name> (permanent)
    };

    struct Action
    {
        ActionType type = ActionType::None;
        std::wstring kind;       // "manual" | "auto"
        int slot = 0;
        std::wstring display_name;
        std::wstring file;       // backup / trash file name (no path)
    };

    // Lifecycle
    bool init();                       // resolves game entry points; call on game thread or once
    void tick(float delta_seconds);    // called from engine tick callback (game thread)

    // UI -> game thread action queue
    void submit_action(const Action& a);

    // Thread-safe status snapshot for the overlay thread
    Status get_status();

    // Settings (thread-safe; persisted in settings.json)
    bool get_auto_load_latest();
    void set_auto_load_latest(bool on);
    bool get_dark_theme();
    void set_dark_theme(bool dark);
    bool get_infinite_revive();
    void set_infinite_revive(bool on);

    // Utility exposed for UI: read summary of a slot's metadata from disk (UI thread safe)
    struct SlotMeta
    {
        bool exists = false;
        bool valid = false;
        int slot = 0;
        std::wstring kind;
        std::wstring display_name;
        std::wstring saved_at;
        int64_t saved_unix = 0;
        int day = 0;
        int cycle = 0;
        double money = 0.0;
        double quota = 0.0;
        double quota_earned = 0.0;
        int item_count = 0;
        int players = 0;
        int version = 0;
    };
    SlotMeta read_slot_meta(const std::wstring& kind, int slot);

    // Backup folder listing (overwrite_* only; legacy before_load_* files are ignored)
    struct BackupItem
    {
        std::wstring file_name;
        std::wstring path;
        std::wstring category;     // "overwrite"
        bool valid = false;
        SlotMeta meta;
        int original_slot = 0;     // for overwrite backups (parsed from filename)
        std::wstring original_kind;
        std::wstring saved_at;
        int64_t saved_unix = 0;
        int day = 0;
        int cycle = 0;
        double money = 0.0;
        double quota = 0.0;
        double quota_earned = 0.0;
        int item_count = 0;
        int version = 0;
    };
    std::vector<BackupItem> list_backups();

    // Trash folder listing (deleted slots)
    struct TrashItem
    {
        std::wstring file_name;
        std::wstring path;
        bool valid = false;
        std::wstring display_name;
        std::wstring from_kind;    // manual | auto
        int from_slot = 0;
        std::wstring deleted_at;
        int64_t deleted_unix = 0;
        std::wstring saved_at;
        int day = 0;
        int cycle = 0;
        double money = 0.0;
        double quota = 0.0;
        double quota_earned = 0.0;
        int item_count = 0;
    };
    std::vector<TrashItem> list_trash();

    // Helper used by the overlay to format a toast-friendly default name
    std::wstring default_slot_name(const std::wstring& kind, int slot);
}