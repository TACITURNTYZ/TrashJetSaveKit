#include "storage.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cwchar>
#include <mutex>

namespace storage
{
    namespace
    {
        std::mutex g_log_mutex;
        std::wstring g_module_dir;
        bool g_module_dir_ready = false;

        std::wstring get_module_path()
        {
            HMODULE hm = nullptr;
            if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                    reinterpret_cast<LPCWSTR>(&get_module_path), &hm))
                return L"";
            wchar_t buf[MAX_PATH * 4];
            DWORD n = GetModuleFileNameW(hm, buf, static_cast<DWORD>(std::size(buf)));
            if (n == 0 || n >= std::size(buf))
                return L"";
            return std::wstring(buf, n);
        }

        std::wstring parent_dir(std::wstring path)
        {
            while (!path.empty() && (path.back() == L'\\' || path.back() == L'/'))
                path.pop_back();
            auto pos = path.find_last_of(L"\\/");
            if (pos == std::wstring::npos)
                return L"";
            return path.substr(0, pos);
        }

        std::wstring join(const std::wstring& a, const std::wstring& b)
        {
            if (a.empty()) return b;
            if (a.back() == L'\\' || a.back() == L'/') return a + b;
            return a + L"\\" + b;
        }

        bool file_exists(const std::wstring& p)
        {
            DWORD attr = GetFileAttributesW(p.c_str());
            return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
        }

        bool read_small_file_utf8(const std::wstring& p, std::string& out)
        {
            HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h == INVALID_HANDLE_VALUE)
                return false;
            LARGE_INTEGER sz{};
            if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > 64 * 1024)
            {
                CloseHandle(h);
                return false;
            }
            out.resize(static_cast<size_t>(sz.QuadPart));
            DWORD got = 0;
            BOOL ok = ReadFile(h, out.data(), static_cast<DWORD>(out.size()), &got, nullptr);
            CloseHandle(h);
            if (!ok) return false;
            out.resize(got);
            // strip UTF-8 BOM
            if (out.size() >= 3 && static_cast<unsigned char>(out[0]) == 0xEF && static_cast<unsigned char>(out[1]) == 0xBB && static_cast<unsigned char>(out[2]) == 0xBF)
                out.erase(0, 3);
            while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' '))
                out.pop_back();
            return !out.empty();
        }

        std::wstring format_wide(const wchar_t* fmt, va_list args)
        {
            wchar_t stack_buf[2048];
            int n = _vsnwprintf_s(stack_buf, std::size(stack_buf), _TRUNCATE, fmt, args);
            if (n >= 0)
                return std::wstring(stack_buf, static_cast<size_t>(n));
            return L"(log format error)";
        }
    }

    std::string to_utf8(const std::wstring& w)
    {
        if (w.empty()) return {};
        int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
        if (n <= 0) return {};
        std::string s(static_cast<size_t>(n), '\0');
        WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
        return s;
    }

    std::wstring from_utf8(const std::string& s)
    {
        if (s.empty()) return {};
        int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
        if (n <= 0) return {};
        std::wstring w(static_cast<size_t>(n), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
        return w;
    }

    std::wstring module_dir()
    {
        if (!g_module_dir_ready)
        {
            g_module_dir = parent_dir(get_module_path());
            g_module_dir_ready = true;
        }
        return g_module_dir;
    }

    std::wstring kit_dir()
    {
        static std::wstring cached;
        static bool tried = false;
        if (tried) return cached;
        tried = true;
        std::string raw;
        std::wstring mod_root = parent_dir(module_dir()); // ...\Mods\TrashJetSaveKit (DLL lives in dlls\)
        std::wstring candidates[2] = {join(module_dir(), L"kit_dir.txt"), join(mod_root, L"kit_dir.txt")};
        for (const auto& cfg : candidates)
        {
            if (!read_small_file_utf8(cfg, raw))
                continue;
            std::wstring dir = from_utf8(raw);
            // Validate: directory must exist.
            DWORD attr = GetFileAttributesW(dir.c_str());
            if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY))
            {
                cached = dir;
                break;
            }
        }
        return cached;
    }

    std::wstring data_root()
    {
        std::wstring k = kit_dir();
        return k.empty() ? module_dir() : k;
    }

    std::wstring saves_dir()
    {
        return join(data_root(), L"saves");
    }

    std::wstring backups_dir()
    {
        return join(saves_dir(), L"backup");
    }

    std::wstring trash_dir()
    {
        return join(saves_dir(), L"trash");
    }

    std::wstring settings_path()
    {
        return join(data_root(), L"settings.json");
    }

    bool ensure_dir(const std::wstring& dir)
    {
        if (dir.empty()) return false;
        std::wstring cur;
        size_t i = 0;
        // Skip drive prefix like "C:\"
        if (dir.size() >= 3 && dir[1] == L':' && (dir[2] == L'\\' || dir[2] == L'/'))
        {
            cur = dir.substr(0, 3);
            i = 3;
        }
        else if (dir.size() >= 2 && dir[0] == L'\\' && dir[1] == L'\\')
        {
            // UNC path: keep first two components intact
            size_t p = dir.find(L'\\', 2);
            if (p == std::wstring::npos) return false;
            p = dir.find(L'\\', p + 1);
            if (p == std::wstring::npos) return false;
            cur = dir.substr(0, p + 1);
            i = p + 1;
        }
        while (i <= dir.size())
        {
            size_t next = dir.find_first_of(L"\\/", i);
            std::wstring part = next == std::wstring::npos ? dir.substr(i) : dir.substr(i, next - i);
            if (!part.empty())
            {
                if (!cur.empty() && cur.back() != L'\\' && cur.back() != L'/')
                    cur.push_back(L'\\');
                cur += part;
                if (!CreateDirectoryW(cur.c_str(), nullptr))
                {
                    DWORD e = GetLastError();
                    if (e != ERROR_ALREADY_EXISTS)
                    {
                        DWORD attr = GetFileAttributesW(cur.c_str());
                        if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY))
                            return false;
                    }
                }
            }
            if (next == std::wstring::npos) break;
            i = next + 1;
        }
        DWORD attr = GetFileAttributesW(dir.c_str());
        return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
    }

    void log_line(const std::wstring& line)
    {
        std::lock_guard<std::mutex> lock(g_log_mutex);
        std::wstring root = data_root();
        if (root.empty())
            root = module_dir();
        if (root.empty())
            return;
        std::wstring file = join(root, L"savekit.log");
        HANDLE h = CreateFileW(file.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE)
            return;
        std::wstring stamped = L"[" + now_local_string() + L"] " + line + L"\r\n";
        std::string utf8 = to_utf8(stamped);
        DWORD written = 0;
        WriteFile(h, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
        CloseHandle(h);
    }

    void log_line(const char* tag, const std::wstring& line)
    {
        std::wstring t = tag ? from_utf8(tag) : L"";
        log_line(L"[" + t + L"] " + line);
    }

    std::wstring now_local_string()
    {
        SYSTEMTIME st{};
        GetLocalTime(&st);
        wchar_t buf[32];
        swprintf_s(buf, L"%04u-%02u-%02u %02u:%02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
        return buf;
    }

    std::wstring now_compact_string()
    {
        SYSTEMTIME st{};
        GetLocalTime(&st);
        wchar_t buf[32];
        swprintf_s(buf, L"%04u%02u%02u_%02u%02u%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
        return buf;
    }

    int64_t now_unix()
    {
        FILETIME ft{};
        GetSystemTimeAsFileTime(&ft);
        ULARGE_INTEGER ui{};
        ui.LowPart = ft.dwLowDateTime;
        ui.HighPart = ft.dwHighDateTime;
        // 100ns intervals since 1601-01-01 -> unix seconds
        return static_cast<int64_t>((ui.QuadPart - 116444736000000000ULL) / 10000000ULL);
    }

    std::wstring slot_path(const std::wstring& kind, int slot)
    {
        wchar_t name[64];
        swprintf_s(name, L"%s_%02d.tjsave", kind.c_str(), slot);
        if (kind == L"backup")
            return join(backups_dir(), name);
        return join(saves_dir(), name);
    }

    bool write_save_file(const std::wstring& path, const nlohmann::json& j)
    {
        // Dump without exceptions escaping
        std::string payload;
        try
        {
            payload = j.dump(1, ' ', false, nlohmann::json::error_handler_t::replace);
        }
        catch (...)
        {
            return false;
        }
        std::wstring tmp = path + L".tmp";
        HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE)
            return false;
        DWORD written = 0;
        BOOL ok = WriteFile(h, payload.data(), static_cast<DWORD>(payload.size()), &written, nullptr);
        if (ok)
            ok = FlushFileBuffers(h);
        CloseHandle(h);
        if (!ok || written != payload.size())
        {
            DeleteFileW(tmp.c_str());
            return false;
        }
        if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        {
            // Fallback: copy then delete
            if (!CopyFileW(tmp.c_str(), path.c_str(), FALSE))
            {
                DeleteFileW(tmp.c_str());
                return false;
            }
            DeleteFileW(tmp.c_str());
        }
        // Verify: parse back
        nlohmann::json check;
        if (!read_save_file(path, check))
            return false;
        return true;
    }

    bool read_save_file(const std::wstring& path, nlohmann::json& out)
    {
        HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE)
            return false;
        LARGE_INTEGER sz{};
        if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > 32 * 1024 * 1024)
        {
            CloseHandle(h);
            return false;
        }
        std::string buf(static_cast<size_t>(sz.QuadPart), '\0');
        DWORD got = 0;
        BOOL ok = ReadFile(h, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr);
        CloseHandle(h);
        if (!ok) return false;
        buf.resize(got);
        if (buf.size() >= 3 && static_cast<unsigned char>(buf[0]) == 0xEF && static_cast<unsigned char>(buf[1]) == 0xBB && static_cast<unsigned char>(buf[2]) == 0xBF)
            buf.erase(0, 3);
        try
        {
            out = nlohmann::json::parse(buf);
            return out.is_object();
        }
        catch (...)
        {
            return false;
        }
    }

    std::vector<FileInfo> list_files(const std::wstring& dir, const std::wstring& pattern)
    {
        std::vector<FileInfo> out;
        if (dir.empty()) return out;
        WIN32_FIND_DATAW fd{};
        std::wstring query = join(dir, pattern.empty() ? L"*" : pattern);
        HANDLE h = FindFirstFileW(query.c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE)
            return out;
        do
        {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                continue;
            FileInfo fi;
            fi.name = fd.cFileName;
            fi.path = join(dir, fd.cFileName);
            out.push_back(std::move(fi));
        } while (FindNextFileW(h, &fd));
        FindClose(h);
        std::sort(out.begin(), out.end(), [](const FileInfo& a, const FileInfo& b) { return a.name > b.name; });
        return out;
    }

    bool file_exists_w(const std::wstring& path)
    {
        return file_exists(path);
    }

    bool copy_file_w(const std::wstring& src, const std::wstring& dst)
    {
        if (!file_exists(src))
            return false;
        return CopyFileW(src.c_str(), dst.c_str(), FALSE) != 0;
    }

    bool delete_file_w(const std::wstring& path)
    {
        if (!file_exists(path))
            return true;
        return DeleteFileW(path.c_str()) != 0;
    }

    bool make_unique_path(const std::wstring& dir, const std::wstring& stem, const std::wstring& ext, std::wstring& out_path)
    {
        if (!ensure_dir(dir))
            return false;
        std::wstring base = join(dir, stem + ext);
        if (!file_exists(base))
        {
            out_path = base;
            return true;
        }
        for (int i = 1; i < 1000; ++i)
        {
            std::wstring cand = join(dir, stem + L"_" + std::to_wstring(i) + ext);
            if (!file_exists(cand))
            {
                out_path = cand;
                return true;
            }
        }
        return false;
    }

    void prune_matching(const std::wstring& dir, const std::wstring& pattern, size_t keep)
    {
        std::vector<FileInfo> files = list_files(dir, pattern);
        // list_files returns newest-first (names sort descending); delete from the tail.
        if (files.size() <= keep)
            return;
        for (size_t i = keep; i < files.size(); ++i)
            delete_file_w(files[i].path);
    }

    bool copy_to_backup(const std::wstring& source_file, const std::wstring& prefix, const std::wstring& suffix, std::wstring& out_path)
    {
        if (!ensure_dir(backups_dir()))
            return false;
        std::wstring stem = prefix + L"_" + now_compact_string();
        if (!suffix.empty())
            stem += L"_" + suffix;
        if (!make_unique_path(backups_dir(), stem, L".tjsave", out_path))
            return false;
        if (!copy_file_w(source_file, out_path))
            return false;
        return true;
    }

    Settings load_settings()
    {
        Settings s;
        nlohmann::json j;
        if (!read_save_file(settings_path(), j))
            return s;
        try
        {
            auto it = j.find("auto_load_latest");
            if (it != j.end() && it->is_boolean())
                s.auto_load_latest = it->get<bool>();
            auto th = j.find("theme");
            if (th != j.end())
            {
                if (th->is_string())
                {
                    std::string t = th->get<std::string>();
                    s.dark_theme = (t == "dark");
                }
                else if (th->is_boolean())
                {
                    s.dark_theme = th->get<bool>();
                }
            }
            auto ir = j.find("infinite_revive");
            if (ir != j.end() && ir->is_boolean())
                s.infinite_revive = ir->get<bool>();
        }
        catch (...)
        {
        }
        return s;
    }

    bool save_settings(const Settings& s)
    {
        nlohmann::json j = nlohmann::json::object();
        j["auto_load_latest"] = s.auto_load_latest;
        j["theme"] = s.dark_theme ? "dark" : "light";
        j["infinite_revive"] = s.infinite_revive;
        return write_save_file(settings_path(), j);
    }
}