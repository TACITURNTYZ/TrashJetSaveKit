#pragma once
// Portable storage helpers: path resolution, logging, UTF conversions, atomic
// JSON save files, backup files, trash folder and settings.

#include <cstdint>
#include <string>
#include <vector>

#include "nlohmann/json.hpp"

namespace storage
{
    // Directories
    std::wstring module_dir();            // directory containing our DLL
    std::wstring kit_dir();               // configured kit directory (may be empty)
    std::wstring data_root();             // kit_dir if valid, else module_dir
    std::wstring saves_dir();             // <data_root>\saves
    std::wstring backups_dir();           // <saves>\backup
    std::wstring trash_dir();             // <saves>\trash
    std::wstring settings_path();         // <data_root>\settings.json
    bool ensure_dir(const std::wstring& dir);

    // Strings
    std::string to_utf8(const std::wstring& w);
    std::wstring from_utf8(const std::string& s);

    // Logging
    void log_line(const std::wstring& line);
    void log_line(const char* tag, const std::wstring& line);

    // Time
    std::wstring now_local_string();      // "YYYY-MM-DD HH:MM:SS"
    std::wstring now_compact_string();    // "YYYYMMDD_HHMMSS"
    int64_t now_unix();

    // Save files
    // kind: "manual" | "auto" | "backup"
    std::wstring slot_path(const std::wstring& kind, int slot); // manual/auto 1..8
    bool write_save_file(const std::wstring& path, const nlohmann::json& j);
    bool read_save_file(const std::wstring& path, nlohmann::json& out);

    // Generic file helpers
    struct FileInfo
    {
        std::wstring name;
        std::wstring path;
    };
    std::vector<FileInfo> list_files(const std::wstring& dir, const std::wstring& pattern);
    bool file_exists_w(const std::wstring& path);
    bool copy_file_w(const std::wstring& src, const std::wstring& dst);
    bool delete_file_w(const std::wstring& path);
    bool make_unique_path(const std::wstring& dir, const std::wstring& stem, const std::wstring& ext, std::wstring& out_path);
    void prune_matching(const std::wstring& dir, const std::wstring& pattern, size_t keep);
    // Copy source_file into <saves>\backup\<prefix>_<timestamp>[_kk]_<suffix>.tjsave
    bool copy_to_backup(const std::wstring& source_file, const std::wstring& prefix, const std::wstring& suffix, std::wstring& out_path);

    // Settings (settings.json in kit root)
    struct Settings
    {
        bool auto_load_latest = false;
        bool dark_theme = false; // default: light (white) theme
        bool infinite_revive = true; // default on: keep RescueLines topped up at 3
    };
    Settings load_settings();
    bool save_settings(const Settings& s);
}