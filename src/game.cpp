#include "game.hpp"
#include "api.hpp"
#include "storage.hpp"
#include "overlay.hpp"
#include "enterlobby_sig.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cwchar>
#include <cwctype>
#include <mutex>
#include <string>
#include <vector>

namespace game
{
    namespace
    {
        constexpr const wchar_t* kFormat = L"TrashJetSaveKit";
        constexpr int kFormatVersion = 1;
        constexpr const wchar_t* kGameVersion = L"UE5.8-CL-58210709";
        // ATJGameMode has a private, non-reflected int32 Rescue Line counter at +0x39C
        // (confirmed in the game's fall/rescue code: it reads [GameMode+0x39C], if <= 0
        // marks the crew lost overboard, otherwise decrements it and reels them back in).
        // The actual fall/rescue logic reads this counter; GameState.RescueLines is only
        // the replicated display/snapshot value.
        constexpr ptrdiff_t kGameModeRescueLinesOffset = 0x39C;

        const wchar_t* kGameStateProps[] = {
            L"Phase", L"PhaseStart", L"StartAt", L"TurnAt", L"TerminalProgramOffset",
            L"Day", L"Cycle", L"FlightsLeft", L"Money", L"Quota", L"QuotaEarned",
            L"Upgrades", L"RescueLines", L"HereBiome", L"HereSky", L"DaySky",
            L"SelectedContract", L"Contracts", L"Active", L"Results", L"ResultTotal",
            L"ResultTitle", L"ResultStars", L"Objective", L"SeatsTaken",
            L"bFired", L"bStaging", L"bFriendsOnly", L"bGateOpen", L"bCheckingPassports",
            L"GateScanAt", L"bGateFreight", L"CargoShortfall"};

        const wchar_t* kPlaneProps[] = {
            L"WindowBroken", L"WindowPatched"};

        const wchar_t* kPlayerProps[] = {
            L"Served", L"Fixed", L"Falls", L"ColorIndex", L"Look", L"bReady", L"bHost", L"PlayerNamePrivate"};

        const wchar_t* kItemProps[] = {
            L"Kind", L"Tint", L"Seed", L"Charge", L"ClosetSlot", L"Parked",
            L"bActive", L"bOpened", L"bSecured", L"CargoLot"};

        const wchar_t* kToolKindNames[] = {
            L"Extinguisher", L"Hammer", L"Tape", L"Mop", L"Pillow", L"TrashCan",
            L"Trolley", L"LifeRing", L"Broom", L"Blaster", L"Magnet", L"DoorPatch",
            L"RoboVac", L"Blower", L"DartGun", L"Megaphone"};

        struct Ctx
        {
            void* gs = nullptr;
            void* gm = nullptr;
            void* plane = nullptr;
            void* pc = nullptr;
            void* ps = nullptr;
            void* world = nullptr;
            bool valid() const { return gs && gm && plane && pc && ps && world; }
        };

        // ---- shared state ----
        std::mutex g_mutex;
        Status g_status;
        std::vector<Action> g_actions;
        Ctx g_ctx;
        storage::Settings g_settings;
        bool g_settings_loaded = false;
        float g_time = 0.0f;
        float g_last_refresh = -100.0f;
        float g_suppress_until = 0.0f;
        float g_auto_due_at = 0.0f;
        float g_auto_give_up_at = 0.0f;
        bool g_had_world_nonlobby = false;
        bool g_first_status = true;
        bool g_inited = false;
        void* g_enter_lobby = nullptr;
        bool g_enter_lobby_scanned = false;

        // Auto-load-latest state
        void* g_auto_load_world = nullptr;
        float g_auto_load_due_at = 0.0f;
        void* g_auto_load_attempted_world = nullptr;

        // Current progress source (guarded by g_mutex)
        std::wstring g_source_kind;
        int g_source_slot = 0;
        std::wstring g_source_name;
        std::wstring g_source_time;
        void* g_source_world = nullptr;
        bool g_source_deleted = false;

        constexpr size_t kMaxNameChars = 24;
        constexpr int kAutoBackupKeep = 20;
        constexpr int kTrashKeep = 20;

        // ---- string / parse helpers ----
        std::wstring trim(const std::wstring& s)
        {
            size_t b = 0, e = s.size();
            while (b < e && iswspace(s[b])) ++b;
            while (e > b && iswspace(s[e - 1])) --e;
            return s.substr(b, e - b);
        }

        std::wstring pad_slot(int slot)
        {
            wchar_t buf[16];
            swprintf_s(buf, L"%02d", slot);
            return buf;
        }

        // Truncate to at most max_chars Unicode code points, keeping valid UTF-8 input intact.
        std::wstring limit_chars(const std::wstring& s, size_t max_chars)
        {
            if (s.size() <= max_chars) return s;
            return s.substr(0, max_chars);
        }

        std::wstring sanitize_name(const std::wstring& raw, size_t max_chars = kMaxNameChars)
        {
            std::wstring t = trim(raw);
            if (t.size() > max_chars) t = limit_chars(t, max_chars);
            while (!t.empty() && iswspace(t.back())) t.pop_back();
            return t;
        }

        bool valid_file_name(const std::wstring& name)
        {
            if (name.empty() || name.size() > 200) return false;
            if (name.find(L'/') != std::wstring::npos || name.find(L'\\') != std::wstring::npos) return false;
            if (name.find(L"..") != std::wstring::npos) return false;
            if (name.size() < 8 || name.compare(name.size() - 7, 7, L".tjsave") != 0) return false;
            return true;
        }

        std::wstring kind_label(const std::wstring& kind)
        {
            if (kind == L"auto") return L"自动档";
            if (kind == L"manual") return L"手动档";
            if (kind == L"backup") return L"备份";
            return kind;
        }

        // ---- message helpers ----
        void emit_message_locked(const std::wstring& title, const std::wstring& detail, MsgKind kind)
        {
            g_status.message_title = title;
            g_status.message_detail = detail;
            g_status.message_kind = kind;
            g_status.last_message = detail.empty() ? title : (title + L" · " + detail);
            g_status.message_seq++;
        }

        void emit_message(const std::wstring& title, const std::wstring& detail, MsgKind kind)
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            emit_message_locked(title, detail, kind);
        }

        // ---- progress source helpers ----
        void clear_source_locked()
        {
            g_source_kind.clear();
            g_source_slot = 0;
            g_source_name.clear();
            g_source_time.clear();
            g_source_world = nullptr;
            g_source_deleted = false;
        }

        void set_source(const std::wstring& kind, int slot, const std::wstring& name, void* world, const std::wstring& time_override = L"")
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            g_source_kind = kind;
            g_source_slot = slot;
            g_source_name = name;
            g_source_time = time_override.empty() ? storage::now_local_string() : time_override;
            g_source_world = world;
            g_source_deleted = false;
        }

        void mark_source_deleted_if_matches(const std::wstring& kind, int slot)
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            if (g_source_kind == kind && g_source_slot == slot)
                g_source_deleted = true;
        }

        void update_source_name_if_matches(const std::wstring& kind, int slot, const std::wstring& name)
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            if (g_source_kind == kind && g_source_slot == slot)
                g_source_name = name;
        }

        std::wstring build_source_desc_locked()
        {
            if (g_source_kind.empty()) return L"";
            if (g_source_kind == L"backup")
            {
                return L"备份恢复 · " + g_source_name;
            }
            std::wstring desc = kind_label(g_source_kind) + L" " + std::to_wstring(g_source_slot);
            if (!g_source_name.empty()) desc += L" · 「" + g_source_name + L"」";
            if (g_source_deleted)
                desc += L"（已删除，当前进度仍在内存中）";
            else if (!g_source_time.empty())
                desc += L"（" + g_source_time + L"）";
            return desc;
        }

        bool text_to_bool(const std::wstring& raw, bool def)
        {
            std::wstring t = trim(raw);
            if (t == L"True" || t == L"true" || t == L"TRUE" || t == L"1") return true;
            if (t == L"False" || t == L"false" || t == L"FALSE" || t == L"0") return false;
            return def;
        }

        bool text_to_i64(const std::wstring& raw, int64_t& out)
        {
            std::wstring t = trim(raw);
            if (t.empty()) return false;
            wchar_t* end = nullptr;
            errno = 0;
            long long v = wcstoll(t.c_str(), &end, 10);
            if (end && *end == 0 && errno == 0)
            {
                out = static_cast<int64_t>(v);
                return true;
            }
            return false;
        }

        bool text_to_double(const std::wstring& raw, double& out)
        {
            std::wstring t = trim(raw);
            if (t.empty()) return false;
            wchar_t* end = nullptr;
            double v = wcstod(t.c_str(), &end);
            if (end && end != t.c_str())
            {
                out = v;
                return true;
            }
            return false;
        }

        int kind_from_text(const std::wstring& raw)
        {
            int64_t v = 0;
            if (text_to_i64(raw, v)) return static_cast<int>(v);
            std::wstring t = raw;
            auto pos = t.rfind(L"::");
            if (pos != std::wstring::npos) t = t.substr(pos + 2);
            for (int i = 0; i < static_cast<int>(std::size(kToolKindNames)); ++i)
            {
                if (_wcsicmp(t.c_str(), kToolKindNames[i]) == 0) return i + 1;
            }
            if (_wcsicmp(t.c_str(), L"None") == 0) return 0;
            return -1;
        }

        int64_t export_i64(void* obj, const wchar_t* name, int64_t def)
        {
            std::wstring t;
            if (!api::export_property(obj, name, t)) return def;
            int64_t v = 0;
            if (text_to_i64(t, v)) return v;
            if (wcscmp(name, L"Kind") == 0)
            {
                int k = kind_from_text(t);
                if (k >= 0) return k;
            }
            return def;
        }

        double export_double(void* obj, const wchar_t* name, double def)
        {
            std::wstring t;
            if (!api::export_property(obj, name, t)) return def;
            double v = 0.0;
            if (text_to_double(t, v)) return v;
            return def;
        }

        bool export_bool(void* obj, const wchar_t* name, bool def)
        {
            std::wstring t;
            if (!api::export_property(obj, name, t)) return def;
            return text_to_bool(t, def);
        }

        int32_t read_gm_rescue_lines(void* gm)
        {
            if (!gm) return 0;
            return *reinterpret_cast<const volatile int32_t*>(
                reinterpret_cast<const uint8_t*>(gm) + kGameModeRescueLinesOffset);
        }

        void write_gm_rescue_lines(void* gm, int32_t v)
        {
            if (!gm) return;
            *reinterpret_cast<volatile int32_t*>(
                reinterpret_cast<uint8_t*>(gm) + kGameModeRescueLinesOffset) = v;
        }

        std::wstring hex_encode(const uint8_t* data, size_t len)
        {
            static const wchar_t* digits = L"0123456789abcdef";
            std::wstring s;
            s.resize(len * 2);
            for (size_t i = 0; i < len; ++i)
            {
                s[i * 2] = digits[data[i] >> 4];
                s[i * 2 + 1] = digits[data[i] & 0xF];
            }
            return s;
        }

        bool hex_decode(const std::wstring& s, uint8_t* out, size_t len)
        {
            if (s.size() != len * 2) return false;
            auto val = [](wchar_t c) -> int {
                if (c >= L'0' && c <= L'9') return c - L'0';
                if (c >= L'a' && c <= L'f') return c - L'a' + 10;
                if (c >= L'A' && c <= L'F') return c - L'A' + 10;
                return -1;
            };
            for (size_t i = 0; i < len; ++i)
            {
                int hi = val(s[i * 2]), lo = val(s[i * 2 + 1]);
                if (hi < 0 || lo < 0) return false;
                out[i] = static_cast<uint8_t>((hi << 4) | lo);
            }
            return true;
        }

        std::string json_str(const nlohmann::json& j, const char* key, const char* def = "")
        {
            try
            {
                auto it = j.find(key);
                if (it != j.end() && it->is_string()) return it->get<std::string>();
            }
            catch (...)
            {
            }
            return def;
        }

        int64_t json_int(const nlohmann::json& j, const char* key, int64_t def = 0)
        {
            try
            {
                auto it = j.find(key);
                if (it != j.end() && it->is_number()) return it->get<int64_t>();
                if (it != j.end() && it->is_number_float()) return static_cast<int64_t>(it->get<double>());
            }
            catch (...)
            {
            }
            return def;
        }

        // ---- object helpers ----
        bool is_cdo_name(const std::wstring& full)
        {
            return full.find(L"Default__") != std::wstring::npos;
        }

        void* read_object_field(void* obj, const wchar_t* prop_name)
        {
            if (!obj) return nullptr;
            void* slot = api::get_value_ptr(obj, prop_name);
            if (!slot) return nullptr;
            return *reinterpret_cast<void**>(slot);
        }

        bool same_world(void* obj, void* world)
        {
            if (!obj || !world) return false;
            return api::world_of(obj) == world;
        }

        void* pick_world_obj(const std::vector<void*>& objs, void* world, bool need_player_field)
        {
            for (void* o : objs)
            {
                if (!o) continue;
                if (is_cdo_name(api::full_name(o))) continue;
                if (api::world_of(o) != world) continue;
                if (need_player_field && !read_object_field(o, L"Player"))
                    continue;
                return o;
            }
            return nullptr;
        }

        bool resolve_context(Ctx& c)
        {
            c = Ctx{};
            if (!api::ready()) return false;

            std::vector<void*> gs_all = api::find_all(L"TJGameState");
            for (void* o : gs_all)
            {
                if (!o) continue;
                void* w = api::world_of(o);
                if (!w) continue;
                if (is_cdo_name(api::full_name(o))) continue;
                c.gs = o;
                c.world = w;
                break;
            }
            if (!c.gs) return false;

            std::vector<void*> gm_all = api::find_all(L"TJGameMode");
            c.gm = pick_world_obj(gm_all, c.world, false);

            // Plane: prefer GS.Plane object property
            void* plane = read_object_field(c.gs, L"Plane");
            if (plane && same_world(plane, c.world))
                c.plane = plane;
            if (!c.plane)
            {
                std::vector<void*> pl_all = api::find_all(L"TJPlane");
                c.plane = pick_world_obj(pl_all, c.world, false);
            }

            // Player controller: prefer one with a non-null Player field
            std::vector<void*> pc_all = api::find_all(L"TJPlayerController");
            c.pc = pick_world_obj(pc_all, c.world, true);
            if (!c.pc)
                c.pc = pick_world_obj(pc_all, c.world, false);

            // Player state from PC->PlayerState
            if (c.pc)
            {
                void* ps = read_object_field(c.pc, L"PlayerState");
                if (ps && same_world(ps, c.world))
                    c.ps = ps;
            }
            if (!c.ps)
            {
                std::vector<void*> ps_all = api::find_all(L"TJPlayerState");
                c.ps = pick_world_obj(ps_all, c.world, false);
            }
            return c.valid();
        }

        bool is_persistent_item(void* item)
        {
            if (!item) return false;
            int kind = static_cast<int>(export_i64(item, L"Kind", -1));
            if (kind <= 0) return false;
            int64_t closet = export_i64(item, L"ClosetSlot", -1);
            if (closet >= 0) return true;
            if (kind >= 1 && kind <= 16)
            {
                int64_t cargo = export_i64(item, L"CargoLot", -1);
                if (cargo < 0) return true;
            }
            return false;
        }

        bool call_func(void* obj, const wchar_t* func_name, void* parms, size_t parms_size)
        {
            if (!obj) return false;
            void* fn = api::get_function(obj, func_name);
            if (!fn) return false;
            uint16_t need = api::function_parms_size(fn);
            size_t total = std::max<size_t>({static_cast<size_t>(need), parms_size, static_cast<size_t>(16)});
            // Over-allocate & 16-byte aligned storage (operator new provides this on x64).
            uint64_t storage[8] = {};
            std::vector<uint8_t> heap;
            void* p = nullptr;
            if (total <= sizeof(storage))
            {
                p = storage;
            }
            else
            {
                heap.assign(total, 0);
                p = heap.data();
            }
            if (parms && parms_size > 0)
                memcpy(p, parms, std::min<size_t>(parms_size, total));
            api::process_event(obj, fn, p);
            return true;
        }

        void* scan_enter_lobby()
        {
            if (g_enter_lobby_scanned) return g_enter_lobby;
            g_enter_lobby_scanned = true;
            HMODULE base = GetModuleHandleW(nullptr);
            if (!base)
            {
                storage::log_line(L"[game] EnterLobby scan: main module not found");
                return nullptr;
            }
            auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
            if (dos->e_magic != IMAGE_DOS_SIGNATURE)
                return nullptr;
            auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const uint8_t*>(base) + dos->e_lfanew);
            if (nt->Signature != IMAGE_NT_SIGNATURE)
                return nullptr;
            const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
            const size_t sig_len = std::size(kEnterLobbySig);
            std::vector<void*> hits;
            for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i)
            {
                const char* name = reinterpret_cast<const char*>(sec[i].Name);
                if (strncmp(name, ".text", 8) != 0) continue;
                const uint8_t* start = reinterpret_cast<const uint8_t*>(base) + sec[i].VirtualAddress;
                size_t size = sec[i].Misc.VirtualSize;
                if (size < sig_len) continue;
                for (size_t off = 0; off + sig_len <= size; ++off)
                {
                    bool ok = true;
                    for (size_t k = 0; k < sig_len; ++k)
                    {
                        if (kEnterLobbyMask[k] && start[off + k] != kEnterLobbySig[k])
                        {
                            ok = false;
                            break;
                        }
                    }
                    if (ok)
                    {
                        hits.push_back(const_cast<uint8_t*>(start + off));
                        if (hits.size() > 8) break; // unusual; stop collecting
                    }
                }
            }
            if (hits.size() == 1)
            {
                g_enter_lobby = hits[0];
                wchar_t buf[128];
                swprintf_s(buf, L"[game] EnterLobby located at %p", g_enter_lobby);
                storage::log_line(buf);
            }
            else
            {
                wchar_t buf[128];
                swprintf_s(buf, L"[game] EnterLobby signature hit count = %zu (expected 1)", hits.size());
                storage::log_line(buf);
            }
            return g_enter_lobby;
        }

        // ---- snapshot building ----
        void capture_object_props(void* obj, const wchar_t* const* names, size_t count, nlohmann::json& out, int& missing)
        {
            out = nlohmann::json::object();
            if (!obj) return;
            for (size_t i = 0; i < count; ++i)
            {
                std::wstring text;
                if (api::get_property(obj, names[i]) == nullptr)
                {
                    ++missing;
                    continue;
                }
                if (api::export_property(obj, names[i], text))
                    out[storage::to_utf8(names[i])] = storage::to_utf8(text);
                else
                    ++missing;
            }
        }

        bool allowed_now(std::wstring& reason)
        {
            if (!g_status.found)
            {
                reason = L"未检测到游戏世界（请先进入游戏大厅）";
                return false;
            }
            if (!g_status.in_lobby)
            {
                reason = L"只能在航站楼大厅中保存/读取存档";
                return false;
            }
            if (!g_status.is_host)
            {
                reason = L"只有房主可以保存/读取存档";
                return false;
            }
            if (g_status.gate_open)
            {
                reason = L"登机口已打开，无法保存/读取存档";
                return false;
            }
            reason.clear();
            return true;
        }

        std::wstring default_name_for(const std::wstring& kind, int slot, int day, int cycle)
        {
            wchar_t buf[128];
            if (kind == L"auto")
                swprintf_s(buf, L"自动档 %d · 第%d天 第%d班", slot, day, cycle);
            else
                swprintf_s(buf, L"手动档 %d · 第%d天 第%d班", slot, day, cycle);
            return buf;
        }

        bool build_snapshot(const std::wstring& kind, int slot, const std::wstring& display_name, nlohmann::json& out, std::wstring& err)
        {
            Ctx c;
            if (!resolve_context(c))
            {
                err = L"未检测到游戏对象（请进入大厅后再试）";
                return false;
            }
            if (!g_status.in_lobby)
            {
                err = L"只能在航站楼大厅中保存存档";
                return false;
            }
            if (!g_status.is_host)
            {
                err = L"只有房主可以保存存档";
                return false;
            }

            int missing = 0;
            nlohmann::json gs_j, plane_j, ps_j;
            capture_object_props(c.gs, kGameStateProps, std::size(kGameStateProps), gs_j, missing);
            capture_object_props(c.plane, kPlaneProps, std::size(kPlaneProps), plane_j, missing);
            capture_object_props(c.ps, kPlayerProps, std::size(kPlayerProps), ps_j, missing);

            // Items
            nlohmann::json items = nlohmann::json::array();
            int item_fail = 0;
            for (void* o : api::find_all(L"TJItem"))
            {
                if (!o) continue;
                if (!same_world(o, c.world)) continue;
                if (is_cdo_name(api::full_name(o))) continue;
                if (!is_persistent_item(o)) continue;
                nlohmann::json it;
                it["props"] = nlohmann::json::object();
                for (const wchar_t* pn : kItemProps)
                {
                    std::wstring text;
                    if (api::get_property(o, pn) && api::export_property(o, pn, text))
                        it["props"][storage::to_utf8(pn)] = storage::to_utf8(text);
                }
                if (api::spawn_support_ok())
                {
                    api::TransformRaw tr = api::actor_get_transform(o);
                    it["transform"] = storage::to_utf8(hex_encode(tr.bytes, sizeof(tr.bytes)));
                }
                else
                {
                    ++item_fail;
                    continue;
                }
                items.push_back(std::move(it));
            }

            int day = static_cast<int>(export_i64(c.gs, L"Day", 0));
            int cycle = static_cast<int>(export_i64(c.gs, L"Cycle", 0));
            int64_t flights_left = export_i64(c.gs, L"FlightsLeft", 0);
            double money = export_double(c.gs, L"Money", 0.0);
            double quota = export_double(c.gs, L"Quota", 0.0);
            double quota_earned = export_double(c.gs, L"QuotaEarned", 0.0);
            std::wstring phase;
            api::export_property(c.gs, L"Phase", phase);

            int player_count = 0;
            for (void* p : api::find_all(L"TJPlayerState"))
            {
                if (!p) continue;
                if (!same_world(p, c.world)) continue;
                if (is_cdo_name(api::full_name(p))) continue;
                ++player_count;
            }
            if (player_count < 1) player_count = 1;

            std::wstring final_name = display_name.empty() ? default_name_for(kind, slot, day, cycle) : display_name;

            out = nlohmann::json::object();
            out["format"] = storage::to_utf8(kFormat);
            out["version"] = kFormatVersion;
            out["kind"] = storage::to_utf8(kind);
            out["slot"] = slot;
            out["display_name"] = storage::to_utf8(final_name);
            out["saved_at"] = storage::to_utf8(storage::now_local_string());
            out["saved_unix"] = storage::now_unix();
            out["game_version"] = storage::to_utf8(kGameVersion);
            out["summary"] = {
                {"day", day},
                {"cycle", cycle},
                {"flights_left", static_cast<int>(flights_left)},
                {"money", money},
                {"quota", quota},
                {"quota_earned", quota_earned},
                {"item_count", static_cast<int>(items.size())},
                {"players", player_count},
                {"phase", storage::to_utf8(phase)}};
            out["objects"] = {
                {"gamestate", gs_j},
                {"plane", plane_j},
                {"player", ps_j}};
            out["items"] = std::move(items);
            if (missing > 0 || item_fail > 0)
            {
                wchar_t buf[160];
                swprintf_s(buf, L"[game] snapshot captured with %d missing props, %d skipped items", missing, item_fail);
                storage::log_line(buf);
            }
            return true;
        }

        // ---- slot helpers ----
        bool file_exists_w(const std::wstring& p)
        {
            DWORD a = GetFileAttributesW(p.c_str());
            return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
        }

        SlotMeta meta_from_json(const nlohmann::json& j, const std::wstring& kind, int slot)
        {
            SlotMeta m;
            m.kind = kind;
            m.slot = slot;
            std::string fmt = json_str(j, "format");
            if (fmt != storage::to_utf8(kFormat)) return m;
            m.version = static_cast<int>(json_int(j, "version", 0));
            if (m.version != kFormatVersion) return m;
            m.valid = true;
            m.display_name = storage::from_utf8(json_str(j, "display_name"));
            m.saved_at = storage::from_utf8(json_str(j, "saved_at"));
            m.saved_unix = json_int(j, "saved_unix", 0);
            try
            {
                auto it = j.find("summary");
                if (it != j.end() && it->is_object())
                {
                    m.day = static_cast<int>(json_int(*it, "day", 0));
                    m.cycle = static_cast<int>(json_int(*it, "cycle", 0));
                    m.money = it->contains("money") && (*it)["money"].is_number() ? (*it)["money"].get<double>() : 0.0;
                    m.quota = it->contains("quota") && (*it)["quota"].is_number() ? (*it)["quota"].get<double>() : 0.0;
                    m.quota_earned = it->contains("quota_earned") && (*it)["quota_earned"].is_number() ? (*it)["quota_earned"].get<double>() : 0.0;
                    m.item_count = static_cast<int>(json_int(*it, "item_count", 0));
                    m.players = static_cast<int>(json_int(*it, "players", 0));
                }
            }
            catch (...)
            {
            }
            return m;
        }

        void set_message(const std::wstring& msg)
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            g_status.last_message = msg;
            g_status.message_seq++;
        }

        // ---- automatic save ----
        int choose_auto_slot()
        {
            for (int i = 1; i <= 8; ++i)
            {
                if (!file_exists_w(storage::slot_path(L"auto", i)))
                    return i;
            }
            int best = 1;
            int64_t best_time = INT64_MAX;
            for (int i = 1; i <= 8; ++i)
            {
                nlohmann::json j;
                if (!storage::read_save_file(storage::slot_path(L"auto", i), j))
                    return i; // corrupted auto slot: reuse it
                int64_t t = json_int(j, "saved_unix", 0);
                if (t < best_time)
                {
                    best_time = t;
                    best = i;
                }
            }
            return best;
        }

        bool do_auto_save(std::wstring& title, std::wstring& detail, MsgKind& kind)
        {
            std::wstring reason;
            if (!allowed_now(reason))
            {
                title = L"自动保存失败";
                detail = reason;
                kind = MsgKind::Error;
                return false;
            }
            int slot = choose_auto_slot();
            std::wstring name = default_name_for(L"auto", slot, g_status.day, g_status.cycle);
            nlohmann::json snap;
            std::wstring err;
            if (!build_snapshot(L"auto", slot, name, snap, err))
            {
                title = L"自动保存失败";
                detail = err;
                kind = MsgKind::Error;
                return false;
            }
            if (!storage::ensure_dir(storage::saves_dir()))
            {
                title = L"自动保存失败";
                detail = L"无法创建存档目录";
                kind = MsgKind::Error;
                return false;
            }
            if (!storage::write_save_file(storage::slot_path(L"auto", slot), snap))
            {
                title = L"自动保存失败";
                detail = L"写入文件失败（请检查磁盘或杀毒软件拦截）";
                kind = MsgKind::Error;
                return false;
            }
            std::wstring now = storage::now_local_string();
            std::wstring hhmm = now.size() >= 16 ? now.substr(11, 5) : now;
            wchar_t buf[160];
            swprintf_s(buf, L"自动档 %d · 第%d天 第%d班 · %s", slot, g_status.day, g_status.cycle, hhmm.c_str());
            title = L"已自动保存";
            detail = buf;
            kind = MsgKind::Success;
            set_source(L"auto", slot, name, g_ctx.world);
            return true;
        }

        std::wstring default_name_for_display(const std::wstring& kind, int slot, int day, int cycle)
        {
            return default_name_for(kind, slot, day, cycle);
        }

        // ---- applying snapshot ----
        void restore_props_from_json(void* obj, const nlohmann::json& props, const wchar_t* label, int& fail_count,
                                 const wchar_t* const* skip = nullptr, size_t skip_count = 0)
        {
            if (!obj || !props.is_object()) return;
            for (auto it = props.begin(); it != props.end(); ++it)
            {
                if (!it.value().is_string()) continue;
                std::wstring name = storage::from_utf8(it.key());
                bool skipped = false;
                for (size_t k = 0; k < skip_count; ++k)
                {
                    if (name == skip[k]) { skipped = true; break; }
                }
                if (skipped) continue;
                std::wstring text = storage::from_utf8(it.value().get<std::string>());
                if (api::get_property(obj, name.c_str()) == nullptr)
                {
                    ++fail_count;
                    storage::log_line(L"[load] property missing on " + std::wstring(label) + L": " + name);
                    continue;
                }
                if (!api::import_property(obj, name.c_str(), text))
                {
                    ++fail_count;
                    storage::log_line(L"[load] ImportText failed on " + std::wstring(label) + L": " + name);
                }
            }
        }

        bool apply_snapshot(const nlohmann::json& snap, std::wstring& msg)
        {
            Ctx c;
            if (!resolve_context(c))
            {
                msg = L"读档失败：未检测到游戏对象";
                return false;
            }
            std::wstring reason;
            if (!allowed_now(reason))
            {
                msg = L"读档失败：" + reason;
                return false;
            }

            // Validate basic structure
            if (json_str(snap, "format") != storage::to_utf8(kFormat) || static_cast<int>(json_int(snap, "version", 0)) != kFormatVersion)
            {
                msg = L"读档失败：存档文件格式不匹配或已损坏";
                return false;
            }
            auto objs_it = snap.find("objects");
            auto items_it = snap.find("items");
            if (objs_it == snap.end() || !objs_it->is_object() || items_it == snap.end() || !items_it->is_array())
            {
                msg = L"读档失败：存档内容不完整";
                return false;
            }

            // Resolve item class before touching the world
            void* item_class = nullptr;
            if (!items_it->empty())
            {
                if (!api::spawn_support_ok())
                {
                    msg = L"读档失败：当前环境未提供生成物品所需的接口（请查看 savekit.log）";
                    return false;
                }
                item_class = api::find_object_path(L"/Script/TrashJet.TJItem");
                if (!item_class)
                {
                    // Fallback: ask any existing TJItem instance (or its CDO) for its UClass.
                    std::vector<void*> existing = api::find_all(L"TJItem");
                    for (void* o : existing)
                    {
                        if (!o) continue;
                        void* cls = api::class_of(o);
                        if (cls)
                        {
                            item_class = cls;
                            break;
                        }
                    }
                    if (item_class)
                        storage::log_line(L"[load] item class resolved from existing TJItem instance");
                }
                if (!item_class)
                {
                    msg = L"读档失败：找不到物品类 TJItem（游戏版本可能已更新）";
                    return false;
                }
                storage::log_line(L"[load] item class = " + api::full_name(item_class));
            }

            int prop_fails = 0;

            // 1) Restore object properties
            const auto& objs = *objs_it;
            if (objs.contains("gamestate") && objs["gamestate"].is_object())
            {
                if (g_status.player_count > 1)
                {
                    // Multiplayer: keep session-level lobby fields owned by the live room.
                    static const wchar_t* kSkipMulti[] = {L"bFriendsOnly", L"SeatsTaken"};
                    restore_props_from_json(c.gs, objs["gamestate"], L"GameState", prop_fails,
                                            kSkipMulti, std::size(kSkipMulti));
                }
                else
                {
                    restore_props_from_json(c.gs, objs["gamestate"], L"GameState", prop_fails);
                }
            }
            if (objs.contains("plane") && objs["plane"].is_object())
                restore_props_from_json(c.plane, objs["plane"], L"Plane", prop_fails);
            if (objs.contains("player") && objs["player"].is_object())
                restore_props_from_json(c.ps, objs["player"], L"PlayerState", prop_fails);

            // Sync the native GameMode Rescue Line counter with the restored
            // GameState.RescueLines value; the game's fall logic reads the former.
            if (c.gm)
            {
                int64_t saved_rescue = export_i64(c.gs, L"RescueLines", 0);
                if (saved_rescue < 0) saved_rescue = 0;
                if (saved_rescue > 3) saved_rescue = 3;
                int32_t old_gm_rescue = read_gm_rescue_lines(c.gm);
                write_gm_rescue_lines(c.gm, static_cast<int32_t>(saved_rescue));
                storage::log_line(L"[load] GameMode RescueLines " + std::to_wstring(old_gm_rescue) +
                                  L" -> " + std::to_wstring(saved_rescue));
            }

            // 3) Release items held by crew
            {
                float zero = 0.0f;
                for (void* crew : api::find_all(L"TJCrew"))
                {
                    if (!crew || !same_world(crew, c.world)) continue;
                    void* held = read_object_field(crew, L"Held");
                    if (!held) continue;
                    if (!call_func(crew, L"ServerRelease", &zero, sizeof(zero)))
                        storage::log_line(L"[load] ServerRelease not available on TJCrew");
                }
            }

            // 4) Destroy persistent items
            int destroyed = 0;
            for (void* item : api::find_all(L"TJItem"))
            {
                if (!item || !same_world(item, c.world)) continue;
                if (is_cdo_name(api::full_name(item))) continue;
                if (!is_persistent_item(item)) continue;
                api::destroy_actor(item);
                ++destroyed;
            }

            // 5) Respawn saved items
            int spawned = 0, spawn_failed = 0;
            for (auto it = items_it->begin(); it != items_it->end(); ++it)
            {
                if (!it->is_object()) continue;
                std::wstring hex = storage::from_utf8(json_str(*it, "transform"));
                api::TransformRaw tr{};
                if (!hex_decode(hex, tr.bytes, sizeof(tr.bytes)))
                {
                    ++spawn_failed;
                    storage::log_line(L"[load] item skipped: bad transform hex");
                    continue;
                }
                void* actor = api::begin_deferred_spawn(c.gs, item_class, tr, 1 /*AlwaysSpawn*/, nullptr);
                if (!actor)
                {
                    ++spawn_failed;
                    storage::log_line(L"[load] BeginDeferredActorSpawnFromClass returned null");
                    continue;
                }
                auto pit = it->find("props");
                if (pit != it->end() && pit->is_object())
                    restore_props_from_json(actor, *pit, L"Item", prop_fails);
                api::finish_spawning_actor(actor, tr);

                call_func(actor, L"OnRep_Kind", nullptr, 0);
                call_func(actor, L"OnRep_Tint", nullptr, 0);
                call_func(actor, L"OnRep_ClosetSlot", nullptr, 0);
                bool opened = text_to_bool(storage::from_utf8(json_str(*pit, "bOpened")), false);
                bool secured = text_to_bool(storage::from_utf8(json_str(*pit, "bSecured")), false);
                if (opened) call_func(actor, L"OnRep_Opened", nullptr, 0);
                if (secured) call_func(actor, L"OnRep_Secured", nullptr, 0);
                ++spawned;
            }

            // 6) Plane window replication hook
            call_func(c.plane, L"OnRep_Windows", nullptr, 0);

            // 7) Refresh lobby / passengers
            bool lobby_called = false;
            void* enter = scan_enter_lobby();
            if (enter && c.gm)
            {
                using EnterLobbyFn = void (*)(void*, uint8_t);
                reinterpret_cast<EnterLobbyFn>(enter)(c.gm, 0);
                lobby_called = true;
            }
            if (!lobby_called)
                storage::log_line(L"[load] EnterLobby entry not available; lobby passengers may not refresh");

            wchar_t buf[256];
            swprintf_s(buf, L"读档完成：物品 %d 个（失败 %d），属性失败 %d 项，清理旧物品 %d 个%s",
                       spawned, spawn_failed, prop_fails, destroyed, lobby_called ? L"" : L"，但大厅未刷新");
            storage::log_line(buf);
            msg = buf;
            return true;
        }

// ---- status refresh ----
        void refresh_status()
        {
            g_last_refresh = g_time;
            Status s;
            {
                std::lock_guard<std::mutex> lk(g_mutex);
                s = g_status;
            }
            s.api_ok = api::ready();
            s.auto_load_latest = g_settings.auto_load_latest;
            s.dark_theme = g_settings.dark_theme;
            s.infinite_revive = g_settings.infinite_revive;
            Ctx c;
            bool found = s.api_ok && resolve_context(c);
            s.found = found;
            if (found)
            {
                g_ctx = c;
                // 无限复活：同时保持 GameState 显示值与 GameMode 内部计数为 3 条，
                // 游戏坠落时真正判断的是 GameMode +0x39C 的计数。
                if (s.infinite_revive)
                {
                    int64_t rl = export_i64(c.gs, L"RescueLines", -1);
                    int32_t gm_rl = read_gm_rescue_lines(c.gm);
                    bool gs_low = (rl >= 0 && rl < 3);
                    bool gm_low = (gm_rl < 3);
                    if (gs_low || gm_low)
                    {
                        bool gs_ok = true;
                        if (gs_low)
                            gs_ok = api::import_property(c.gs, L"RescueLines", L"3");
                        if (gm_low)
                            write_gm_rescue_lines(c.gm, 3);
                        if (gs_ok)
                        {
                            std::wstring line = L"[revive] RescueLines";
                            if (gs_low)
                                line += L" GameState " + std::to_wstring(rl) + L" -> 3";
                            if (gm_low)
                            {
                                if (gs_low) line += L" |";
                                line += L" GameMode " + std::to_wstring(gm_rl) + L" -> 3";
                            }
                            storage::log_line(line);
                        }
                        else
                        {
                            static void* s_warn_world = nullptr;
                            if (s_warn_world != c.world)
                            {
                                s_warn_world = c.world;
                                storage::log_line(L"[revive] failed to set RescueLines");
                            }
                        }
                    }
                }
                s.day = static_cast<int>(export_i64(c.gs, L"Day", 0));
                s.cycle = static_cast<int>(export_i64(c.gs, L"Cycle", 0));
                s.flights_left = static_cast<int>(export_i64(c.gs, L"FlightsLeft", 0));
                s.money = export_double(c.gs, L"Money", 0.0);
                s.quota = export_double(c.gs, L"Quota", 0.0);
                s.quota_earned = export_double(c.gs, L"QuotaEarned", 0.0);
                if (!api::export_property(c.gs, L"Phase", s.phase_text))
                    s.phase_text.clear();
                std::wstring pt = trim(s.phase_text);
                std::wstring lower = pt;
                for (auto& ch : lower) ch = static_cast<wchar_t>(towlower(ch));
                s.in_lobby = (lower.find(L"lobby") != std::wstring::npos) || (pt == L"0");
                s.gate_open = export_bool(c.gs, L"bGateOpen", false);
                // Conservative default: unless the game marks us as host, deny.
                s.is_host = export_bool(c.ps, L"bHost", false);
                int pc = 0;
                for (void* p : api::find_all(L"TJPlayerState"))
                {
                    if (!p) continue;
                    if (!same_world(p, c.world)) continue;
                    if (is_cdo_name(api::full_name(p))) continue;
                    ++pc;
                }
                s.player_count = pc < 1 ? 1 : pc;

                std::lock_guard<std::mutex> lk(g_mutex);
                if (g_source_world && g_source_world != c.world)
                    clear_source_locked();
                if (!g_source_kind.empty() && g_source_world == c.world)
                {
                    s.source_kind = g_source_kind;
                    s.source_slot = g_source_slot;
                    s.source_desc = build_source_desc_locked();
                }
                else
                {
                    s.source_kind.clear();
                    s.source_slot = 0;
                    s.source_desc.clear();
                }
                if (!s.in_lobby)
                    s.reason = L"只能在航站楼大厅中保存/读取存档";
                else if (!s.is_host)
                    s.reason = L"只有房主可以保存/读取存档";
                else if (s.gate_open)
                    s.reason = L"登机口已打开，无法保存/读取存档";
                else
                    s.reason.clear();
            }
            else
            {
                g_ctx = Ctx{};
                s.in_lobby = false;
                s.is_host = false;
                s.gate_open = false;
                s.player_count = 0;
                s.reason = s.api_ok ? L"未检测到游戏世界（请先进入游戏大厅）" : L"存档组件未就绪";
                s.source_kind.clear();
                s.source_slot = 0;
                s.source_desc.clear();
            }
            {
                std::lock_guard<std::mutex> lk(g_mutex);
                g_status.api_ok = s.api_ok;
                g_status.found = s.found;
                g_status.in_lobby = s.in_lobby;
                g_status.is_host = s.is_host;
                g_status.gate_open = s.gate_open;
                g_status.player_count = s.player_count;
                g_status.day = s.day;
                g_status.cycle = s.cycle;
                g_status.flights_left = s.flights_left;
                g_status.money = s.money;
                g_status.quota = s.quota;
                g_status.quota_earned = s.quota_earned;
                g_status.phase_text = s.phase_text;
                g_status.reason = s.reason;
                g_status.auto_load_latest = s.auto_load_latest;
                g_status.dark_theme = s.dark_theme;
                g_status.infinite_revive = s.infinite_revive;
                g_status.source_kind = s.source_kind;
                g_status.source_slot = s.source_slot;
                g_status.source_desc = s.source_desc;
            }
        }

        bool pop_action(Action& out)
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            if (g_actions.empty()) return false;
            out = g_actions.front();
            g_actions.erase(g_actions.begin());
            return true;
        }

        bool ensure_manual_name(const std::wstring& raw, int slot, int day, int cycle, std::wstring& out)
        {
            out = sanitize_name(raw);
            if (out.empty())
                out = default_name_for(L"manual", slot, day, cycle);
            return true;
        }

        std::wstring make_overwrite_backup(const std::wstring& path, const std::wstring& kind, int slot)
        {
            std::wstring bpath;
            if (!storage::copy_to_backup(path, L"overwrite", kind + L"_" + pad_slot(slot), bpath))
                return L"";
            storage::prune_matching(storage::backups_dir(), L"overwrite_*.tjsave", kAutoBackupKeep);
            storage::log_line(L"[save] overwrite backup: " + bpath);
            return bpath;
        }

        void execute_action(const Action& a)
        {
            std::wstring title, detail;
            MsgKind kind = MsgKind::Success;
            auto fail = [&](const std::wstring& t, const std::wstring& d) {
                title = t;
                detail = d;
                kind = MsgKind::Error;
            };

            switch (a.type)
            {
            case ActionType::SaveManual:
            {
                refresh_status();
                std::wstring reason;
                if (!allowed_now(reason))
                {
                    fail(L"保存失败", reason);
                    break;
                }
                if (a.slot < 1 || a.slot > 8)
                {
                    fail(L"保存失败", L"无效的栏位编号");
                    break;
                }
                if (!storage::ensure_dir(storage::saves_dir()))
                {
                    fail(L"保存失败", L"无法创建存档目录");
                    break;
                }
                std::wstring nm;
                ensure_manual_name(a.display_name, a.slot, g_status.day, g_status.cycle, nm);
                std::wstring path = storage::slot_path(L"manual", a.slot);
                if (storage::file_exists_w(path))
                {
                    if (make_overwrite_backup(path, L"manual", a.slot).empty())
                    {
                        fail(L"保存失败", L"覆盖前备份旧存档失败，已取消保存");
                        break;
                    }
                }
                nlohmann::json snap;
                std::wstring err;
                if (!build_snapshot(L"manual", a.slot, nm, snap, err))
                {
                    fail(L"保存失败", err);
                    break;
                }
                if (!storage::write_save_file(path, snap))
                {
                    fail(L"保存失败", L"写入文件失败（请检查磁盘或杀毒软件拦截）");
                    break;
                }
                set_source(L"manual", a.slot, nm, g_ctx.world);
                wchar_t buf[200];
                swprintf_s(buf, L"手动档 %d「%s」· 第%d天 第%d班", a.slot, nm.c_str(), g_status.day, g_status.cycle);
                title = L"已保存";
                detail = buf;
                break;
            }
            case ActionType::SaveAuto:
            {
                refresh_status();
                do_auto_save(title, detail, kind);
                break;
            }
            case ActionType::Load:
            {
                refresh_status();
                std::wstring reason;
                if (!allowed_now(reason))
                {
                    fail(L"读取失败", reason);
                    break;
                }
                if ((a.kind != L"manual" && a.kind != L"auto") || a.slot < 1 || a.slot > 8)
                {
                    fail(L"读取失败", L"无效的存档栏位");
                    break;
                }
                nlohmann::json snap;
                if (!storage::read_save_file(storage::slot_path(a.kind, a.slot), snap))
                {
                    fail(L"读取失败", L"存档文件不存在或已损坏");
                    break;
                }
                std::wstring amsg;
                if (!apply_snapshot(snap, amsg))
                {
                    fail(L"读取失败", amsg);
                    break;
                }
                g_suppress_until = g_time + 5.0f;
                g_auto_due_at = 0.0f;
                g_auto_give_up_at = 0.0f;
                g_had_world_nonlobby = false;
                std::wstring dn = storage::from_utf8(json_str(snap, "display_name"));
                std::wstring src_saved_at = storage::from_utf8(json_str(snap, "saved_at"));
                set_source(a.kind, a.slot, dn, g_ctx.world, src_saved_at);
                {
                    auto sit = snap.find("summary");
                    int d = sit != snap.end() && sit->is_object() ? static_cast<int>(json_int(*sit, "day", 0)) : 0;
                    int cy = sit != snap.end() && sit->is_object() ? static_cast<int>(json_int(*sit, "cycle", 0)) : 0;
                    wchar_t buf[200];
                    swprintf_s(buf, L"%s %d「%s」· 第%d天 第%d班", kind_label(a.kind).c_str(), a.slot, dn.c_str(), d, cy);
                    title = L"读取完成";
                    detail = buf;
                }
                storage::log_line(L"[load] " + amsg);
                break;
            }
            case ActionType::DeleteSlot:
            {
                if ((a.kind != L"manual" && a.kind != L"auto") || a.slot < 1 || a.slot > 8)
                {
                    fail(L"删除失败", L"无效的存档栏位");
                    break;
                }
                std::wstring path = storage::slot_path(a.kind, a.slot);
                if (!storage::file_exists_w(path))
                {
                    fail(L"删除失败", L"存档不存在");
                    break;
                }
                nlohmann::json j;
                bool parsed = storage::read_save_file(path, j);
                std::wstring orig_name;
                if (parsed)
                    orig_name = storage::from_utf8(json_str(j, "display_name"));
                std::wstring stem = L"deleted_" + storage::now_compact_string() + L"_" + a.kind + L"_" + pad_slot(a.slot);
                std::wstring out;
                if (!storage::make_unique_path(storage::trash_dir(), stem, L".tjsave", out))
                {
                    fail(L"删除失败", L"无法创建回收站文件");
                    break;
                }
                bool ok = false;
                if (parsed)
                {
                    j["trash"] = {
                        {"deleted_at", storage::to_utf8(storage::now_local_string())},
                        {"deleted_unix", storage::now_unix()},
                        {"from_kind", storage::to_utf8(a.kind)},
                        {"from_slot", a.slot}};
                    ok = storage::write_save_file(out, j);
                }
                else
                {
                    ok = storage::copy_file_w(path, out);
                }
                if (!ok)
                {
                    storage::delete_file_w(out);
                    fail(L"删除失败", L"无法写入回收站文件");
                    break;
                }
                if (!storage::delete_file_w(path))
                {
                    storage::delete_file_w(out);
                    fail(L"删除失败", L"无法删除原存档文件（可能被占用）");
                    break;
                }
                storage::prune_matching(storage::trash_dir(), L"deleted_*.tjsave", kTrashKeep);
                mark_source_deleted_if_matches(a.kind, a.slot);
                wchar_t buf[200];
                swprintf_s(buf, L"%s %d%s · 已移入回收站", kind_label(a.kind).c_str(), a.slot,
                           orig_name.empty() ? L"" : (L"「" + orig_name + L"」").c_str());
                title = L"已删除";
                detail = buf;
                break;
            }
            case ActionType::RenameSlot:
            {
                if (a.kind != L"manual" || a.slot < 1 || a.slot > 8)
                {
                    fail(L"重命名失败", L"只能重命名手动存档");
                    break;
                }
                std::wstring path = storage::slot_path(L"manual", a.slot);
                nlohmann::json j;
                if (!storage::read_save_file(path, j))
                {
                    fail(L"重命名失败", L"存档不存在或已损坏");
                    break;
                }
                if (json_str(j, "format") != storage::to_utf8(kFormat) ||
                    static_cast<int>(json_int(j, "version", 0)) != kFormatVersion)
                {
                    fail(L"重命名失败", L"损坏或版本不匹配的存档无法重命名，请删除");
                    break;
                }
                int d = 0, cy = 0;
                auto sit = j.find("summary");
                if (sit != j.end() && sit->is_object())
                {
                    d = static_cast<int>(json_int(*sit, "day", 0));
                    cy = static_cast<int>(json_int(*sit, "cycle", 0));
                }
                std::wstring nm;
                ensure_manual_name(a.display_name, a.slot, d, cy, nm);
                j["display_name"] = storage::to_utf8(nm);
                if (!storage::write_save_file(path, j))
                {
                    fail(L"重命名失败", L"写入文件失败");
                    break;
                }
                update_source_name_if_matches(L"manual", a.slot, nm);
                wchar_t buf[200];
                swprintf_s(buf, L"手动档 %d「%s」", a.slot, nm.c_str());
                title = L"已重命名";
                detail = buf;
                break;
            }
            case ActionType::RestoreTrash:
            {
                if (!valid_file_name(a.file))
                {
                    fail(L"还原失败", L"无效的文件名");
                    break;
                }
                std::wstring path = storage::trash_dir() + L"\\" + a.file;
                nlohmann::json j;
                if (!storage::read_save_file(path, j))
                {
                    fail(L"还原失败", L"回收站文件不存在或已损坏");
                    break;
                }
                std::wstring fk;
                int fs = 0;
                auto tr = j.find("trash");
                if (tr != j.end() && tr->is_object())
                {
                    fk = storage::from_utf8(json_str(*tr, "from_kind"));
                    fs = static_cast<int>(json_int(*tr, "from_slot", 0));
                }
                if (fk.empty())
                {
                    fk = storage::from_utf8(json_str(j, "kind"));
                    fs = static_cast<int>(json_int(j, "slot", 0));
                }
                if ((fk != L"manual" && fk != L"auto") || fs < 1 || fs > 8)
                {
                    fail(L"还原失败", L"无法确定原栏位（文件可能已损坏）");
                    break;
                }
                if (json_str(j, "format") != storage::to_utf8(kFormat) ||
                    static_cast<int>(json_int(j, "version", 0)) != kFormatVersion)
                {
                    fail(L"还原失败", L"存档格式不匹配或已损坏");
                    break;
                }
                std::wstring target = storage::slot_path(fk, fs);
                if (storage::file_exists_w(target))
                {
                    if (make_overwrite_backup(target, fk, fs).empty())
                    {
                        fail(L"还原失败", L"覆盖前备份现有存档失败，已取消还原");
                        break;
                    }
                }
                j.erase("trash");
                if (!storage::write_save_file(target, j))
                {
                    fail(L"还原失败", L"写入原栏位失败");
                    break;
                }
                storage::delete_file_w(path);
                {
                    std::lock_guard<std::mutex> lk(g_mutex);
                    if (g_source_kind == fk && g_source_slot == fs && g_source_deleted)
                    {
                        g_source_deleted = false;
                        g_source_name = storage::from_utf8(json_str(j, "display_name"));
                    }
                }
                wchar_t buf[200];
                swprintf_s(buf, L"%s %d「%s」", kind_label(fk).c_str(), fs,
                           storage::from_utf8(json_str(j, "display_name")).c_str());
                title = L"已还原";
                detail = buf;
                break;
            }
            case ActionType::DeleteTrashFile:
            {
                if (!valid_file_name(a.file))
                {
                    fail(L"删除失败", L"无效的文件名");
                    break;
                }
                std::wstring path = storage::trash_dir() + L"\\" + a.file;
                if (!storage::file_exists_w(path))
                {
                    fail(L"删除失败", L"回收站文件不存在");
                    break;
                }
                if (!storage::delete_file_w(path))
                {
                    fail(L"删除失败", L"文件无法删除（可能被占用）");
                    break;
                }
                title = L"已永久删除";
                detail = L"回收站存档";
                break;
            }
            case ActionType::ClearTrash:
            {
                std::vector<storage::FileInfo> files = storage::list_files(storage::trash_dir(), L"deleted_*.tjsave");
                if (files.empty())
                {
                    title = L"回收站已经是空的";
                    detail.clear();
                    kind = MsgKind::Info;
                    break;
                }
                int n = 0;
                for (const auto& fi : files)
                {
                    if (storage::delete_file_w(fi.path))
                        ++n;
                }
                title = L"已清空回收站";
                detail = L"共 " + std::to_wstring(n) + L" 份";
                break;
            }
            case ActionType::LoadBackup:
            {
                refresh_status();
                std::wstring reason;
                if (!allowed_now(reason))
                {
                    fail(L"恢复失败", reason);
                    break;
                }
                if (!valid_file_name(a.file))
                {
                    fail(L"恢复失败", L"无效的文件名");
                    break;
                }
                std::wstring path = storage::backups_dir() + L"\\" + a.file;
                nlohmann::json snap;
                if (!storage::read_save_file(path, snap))
                {
                    fail(L"恢复失败", L"备份文件不存在或已损坏");
                    break;
                }
                std::wstring amsg;
                if (!apply_snapshot(snap, amsg))
                {
                    fail(L"恢复失败", amsg);
                    break;
                }
                g_suppress_until = g_time + 5.0f;
                g_auto_due_at = 0.0f;
                g_auto_give_up_at = 0.0f;
                g_had_world_nonlobby = false;
                std::wstring when = storage::from_utf8(json_str(snap, "saved_at"));
                if (when.empty())
                    when = storage::from_utf8(json_str(snap, "display_name"));
                if (when.empty())
                    when = a.file;
                set_source(L"backup", 0, when, g_ctx.world);
                title = L"已从备份恢复";
                detail = when;
                storage::log_line(L"[load] backup restored: " + a.file + L" | " + amsg);
                break;
            }
            case ActionType::DeleteBackupFile:
            {
                if (!valid_file_name(a.file))
                {
                    fail(L"删除失败", L"无效的文件名");
                    break;
                }
                std::wstring path = storage::backups_dir() + L"\\" + a.file;
                if (!storage::file_exists_w(path))
                {
                    fail(L"删除失败", L"备份文件不存在");
                    break;
                }
                if (!storage::delete_file_w(path))
                {
                    fail(L"删除失败", L"文件无法删除（可能被占用）");
                    break;
                }
                title = L"已永久删除";
                detail = L"备份文件";
                break;
            }
            default:
                break;
            }

            {
                std::lock_guard<std::mutex> lk(g_mutex);
                g_status.busy = false;
                if (!title.empty())
                    emit_message_locked(title, detail, kind);
            }
            if (!title.empty())
            {
                std::wstring line = L"[action] " + title;
                if (!detail.empty()) line += L" · " + detail;
                if (kind == MsgKind::Error) line += L" (failed)";
                storage::log_line(line);
            }
        }

        // Find newest valid manual/auto slot by saved_unix. Returns 0 if none.
        int find_latest_valid_slot(std::wstring& kind_out, int& slot_out)
        {
            std::wstring best_kind;
            int best_slot = 0;
            int64_t best_t = -1;
            const wchar_t* kinds[2] = {L"manual", L"auto"};
            for (const wchar_t* k : kinds)
            {
                for (int i = 1; i <= 8; ++i)
                {
                    SlotMeta m = read_slot_meta(k, i);
                    if (!m.exists || !m.valid) continue;
                    if (m.saved_unix >= best_t)
                    {
                        best_t = m.saved_unix;
                        best_kind = k;
                        best_slot = i;
                    }
                }
            }
            kind_out = best_kind;
            slot_out = best_slot;
            return best_slot;
        }

        void maybe_auto_load_latest()
        {
            if (!g_settings.auto_load_latest)
            {
                g_auto_load_world = nullptr;
                g_auto_load_due_at = 0.0f;
                return;
            }
            if (!g_status.found || !g_status.in_lobby || !g_status.is_host || g_status.gate_open || g_status.busy)
            {
                g_auto_load_world = nullptr;
                g_auto_load_due_at = 0.0f;
                return;
            }
            if (!g_status.source_kind.empty())
                return;
            if (!g_ctx.world) return;
            if (g_auto_load_attempted_world == g_ctx.world)
                return;
            if (g_auto_load_world != g_ctx.world)
            {
                g_auto_load_world = g_ctx.world;
                g_auto_load_due_at = g_time + 1.5f;
                return;
            }
            if (g_time < g_auto_load_due_at)
                return;
            g_auto_load_attempted_world = g_ctx.world;
            std::wstring k;
            int slot = 0;
            if (!find_latest_valid_slot(k, slot))
            {
                storage::log_line(L"[autoload] no valid save found");
                return;
            }
            nlohmann::json snap;
            if (!storage::read_save_file(storage::slot_path(k, slot), snap))
            {
                emit_message(L"自动读取失败", L"读取存档文件失败", MsgKind::Error);
                return;
            }
            std::wstring amsg;
            if (!apply_snapshot(snap, amsg))
            {
                emit_message(L"自动读取失败", amsg, MsgKind::Error);
                return;
            }
            g_suppress_until = g_time + 5.0f;
            g_auto_due_at = 0.0f;
            g_auto_give_up_at = 0.0f;
            g_had_world_nonlobby = false;
            g_last_refresh = -100.0f;
            std::wstring dn = storage::from_utf8(json_str(snap, "display_name"));
            std::wstring src_saved_at = storage::from_utf8(json_str(snap, "saved_at"));
            set_source(k, slot, dn, g_ctx.world, src_saved_at);
            std::wstring detail = kind_label(k) + L" " + std::to_wstring(slot) + L"「" + dn + L"」";
            emit_message(L"已自动读取最近存档", detail, MsgKind::Success);
            storage::log_line(L"[autoload] loaded " + detail + L" | " + amsg);
        }
    }

    // ---- public API ----
    bool init()
    {
        if (g_inited) return true;
        g_inited = true;
        api::init();
        scan_enter_lobby();
        storage::ensure_dir(storage::saves_dir());
        storage::ensure_dir(storage::backups_dir());
        storage::ensure_dir(storage::trash_dir());
        g_settings = storage::load_settings();
        g_settings_loaded = true;
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            g_status.auto_load_latest = g_settings.auto_load_latest;
            g_status.dark_theme = g_settings.dark_theme;
            g_status.infinite_revive = g_settings.infinite_revive;
        }
        storage::log_line(L"[game] init, data root = " + storage::data_root());
        return api::ready();
    }

    void tick(float delta_seconds)
    {
        if (!api::ready())
        {
            if (!api::init()) return;
        }
        if (delta_seconds < 0.0f || delta_seconds > 1.0f)
            delta_seconds = 0.016f;
        g_time += delta_seconds;

        if (!g_settings_loaded)
        {
            g_settings = storage::load_settings();
            g_settings_loaded = true;
        }

        if (g_time - g_last_refresh >= 0.25f || g_last_refresh < 0.0f)
        {
            refresh_status();
            if (g_first_status)
                g_first_status = false;
        }

        // Toggle the game's mouse cursor flag when the overlay panel opens/closes.
        {
            static int s_last_ui = -1;
            int ui = overlay::is_ui_open() ? 1 : 0;
            if (ui != s_last_ui)
            {
                s_last_ui = ui;
                if (g_status.found && g_ctx.pc)
                {
                    bool ok = api::import_property(g_ctx.pc, L"bShowMouseCursor", ui ? L"True" : L"False");
                    if (!ok)
                        storage::log_line(L"[game] failed to set bShowMouseCursor on player controller");
                }
            }
        }

        Action act;
        if (pop_action(act))
        {
            {
                std::lock_guard<std::mutex> lk(g_mutex);
                g_status.busy = true;
            }
            execute_action(act);
            g_last_refresh = -100.0f; // force refresh next tick
            refresh_status();
        }

        maybe_auto_load_latest();

        // ---- automatic save state machine ----
        // Only triggered when the player actually returns to the lobby from
        // an in-world non-lobby phase (flight / results), never on a fresh
        // start from the main menu.
        if (g_time < g_suppress_until)
        {
            g_auto_due_at = 0.0f;
            g_auto_give_up_at = 0.0f;
        }
        else if (!g_status.found)
        {
            g_auto_due_at = 0.0f;
            g_auto_give_up_at = 0.0f;
            g_had_world_nonlobby = false;
        }
        else if (!g_status.in_lobby)
        {
            if (!g_had_world_nonlobby)
                storage::log_line(L"[autosave] left lobby; will auto-save on return");
            g_had_world_nonlobby = true;
            g_auto_due_at = 0.0f;
            g_auto_give_up_at = 0.0f;
        }
        else
        {
            if (g_had_world_nonlobby)
            {
                g_had_world_nonlobby = false;
                g_auto_due_at = g_time + 2.0f;
                g_auto_give_up_at = g_auto_due_at + 8.0f;
                storage::log_line(L"[autosave] returned to lobby; auto-save armed (+2s)");
            }
            if (g_auto_due_at > 0.0f && g_time >= g_auto_due_at && !g_status.busy)
            {
                std::wstring reason;
                refresh_status();
                if (allowed_now(reason))
                {
                    g_auto_due_at = 0.0f;
                    g_auto_give_up_at = 0.0f;
                    std::wstring t, d;
                    MsgKind k = MsgKind::Success;
                    bool ok = do_auto_save(t, d, k);
                    emit_message(t, d, k);
                    std::wstring line = L"[autosave] " + t;
                    if (!d.empty()) line += L" · " + d;
                    if (!ok) line += L" (failed)";
                    storage::log_line(line);
                }
                else if (!g_status.in_lobby)
                {
                    g_auto_due_at = 0.0f;
                    g_auto_give_up_at = 0.0f;
                }
                else if (!g_status.is_host)
                {
                    // Clients never auto-save; skip silently.
                    g_auto_due_at = 0.0f;
                    g_auto_give_up_at = 0.0f;
                }
                else if (g_time >= g_auto_give_up_at)
                {
                    g_auto_due_at = 0.0f;
                    g_auto_give_up_at = 0.0f;
                    emit_message(L"自动保存失败", reason, MsgKind::Error);
                    storage::log_line(L"[autosave] gave up: " + reason);
                }
                else
                {
                    g_auto_due_at = g_time + 0.75f;
                }
            }
        }
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            g_status.auto_save_armed = (g_auto_due_at > 0.0f);
        }
    }

    void submit_action(const Action& a)
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        g_actions.push_back(a);
    }

    Status get_status()
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        Status s = g_status;
        s.api_ok = api::ready();
        return s;
    }

    bool get_auto_load_latest()
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        return g_settings.auto_load_latest;
    }

    void set_auto_load_latest(bool on)
    {
        storage::Settings copy;
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            g_settings.auto_load_latest = on;
            g_status.auto_load_latest = on;
            copy = g_settings;
        }
        bool ok = storage::save_settings(copy);
        storage::log_line(std::wstring(L"[settings] auto_load_latest=") + (on ? L"1" : L"0") + (ok ? L"" : L" (save failed)"));
        if (!ok)
            emit_message(L"设置保存失败", L"无法写入 settings.json", MsgKind::Error);
        else
            emit_message(on ? L"已开启自动读取最近存档" : L"已关闭自动读取最近存档", L"进入大厅时生效", MsgKind::Info);
    }

    bool get_dark_theme()
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        return g_settings.dark_theme;
    }

    void set_dark_theme(bool dark)
    {
        storage::Settings copy;
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            g_settings.dark_theme = dark;
            g_status.dark_theme = dark;
            copy = g_settings;
        }
        bool ok = storage::save_settings(copy);
        storage::log_line(std::wstring(L"[settings] theme=") + (dark ? L"dark" : L"light") + (ok ? L"" : L" (save failed)"));
        if (!ok)
            emit_message(L"设置保存失败", L"无法写入 settings.json", MsgKind::Error);
        else
            emit_message(dark ? L"已切换为深色外观" : L"已切换为浅色外观", L"设置已保存，随绿色包一起迁移", MsgKind::Info);
    }

    bool get_infinite_revive()
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        return g_settings.infinite_revive;
    }

    void set_infinite_revive(bool on)
    {
        storage::Settings copy;
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            g_settings.infinite_revive = on;
            g_status.infinite_revive = on;
            copy = g_settings;
        }
        bool ok = storage::save_settings(copy);
        storage::log_line(std::wstring(L"[settings] infinite_revive=") + (on ? L"1" : L"0") + (ok ? L"" : L" (save failed)"));
        if (!ok)
            emit_message(L"设置保存失败", L"无法写入 settings.json", MsgKind::Error);
        else if (on)
            emit_message(L"已开启无限复活", L"始终保留 3 条救援绳，掉下飞机可无限次被拉回；联机时由房主开启生效", MsgKind::Info);
        else
            emit_message(L"已关闭无限复活", L"不再自动补充救援绳，按当前剩余次数正常消耗", MsgKind::Info);
    }

    SlotMeta read_slot_meta(const std::wstring& kind, int slot)
    {
        SlotMeta m;
        m.kind = kind;
        m.slot = slot;
        std::wstring path = storage::slot_path(kind, slot);
        nlohmann::json j;
        if (!storage::read_save_file(path, j))
            return m;
        m = meta_from_json(j, kind, slot);
        m.exists = true;
        m.kind = kind;
        m.slot = slot;
        return m;
    }

    std::wstring default_slot_name(const std::wstring& kind, int slot)
    {
        Status s = get_status();
        return default_name_for(kind, slot, s.day, s.cycle);
    }

    std::vector<BackupItem> list_backups()
    {
        std::vector<BackupItem> out;
        for (const auto& fi : storage::list_files(storage::backups_dir(), L"*.tjsave"))
        {
            BackupItem bi;
            bi.file_name = fi.name;
            bi.path = fi.path;
            if (fi.name.rfind(L"overwrite_", 0) == 0)
                bi.category = L"overwrite";
            else
                continue; // legacy before_load backups are no longer listed or restored
            nlohmann::json j;
            if (storage::read_save_file(fi.path, j))
            {
                std::wstring jk = storage::from_utf8(json_str(j, "kind"));
                int js = static_cast<int>(json_int(j, "slot", 0));
                SlotMeta m = meta_from_json(j, jk, js);
                bi.meta = m;
                bi.valid = m.valid;
                bi.version = m.version;
                bi.saved_at = m.saved_at;
                bi.saved_unix = m.saved_unix;
                bi.day = m.day;
                bi.cycle = m.cycle;
                bi.money = m.money;
                bi.quota = m.quota;
                bi.quota_earned = m.quota_earned;
                bi.item_count = m.item_count;
                if (bi.category == L"overwrite")
                {
                    bi.original_kind = jk;
                    bi.original_slot = js;
                }
            }
            out.push_back(std::move(bi));
        }
        return out;
    }

    std::vector<TrashItem> list_trash()
    {
        std::vector<TrashItem> out;
        for (const auto& fi : storage::list_files(storage::trash_dir(), L"*.tjsave"))
        {
            TrashItem ti;
            ti.file_name = fi.name;
            ti.path = fi.path;
            nlohmann::json j;
            if (storage::read_save_file(fi.path, j))
            {
                ti.valid = (json_str(j, "format") == storage::to_utf8(kFormat) &&
                            static_cast<int>(json_int(j, "version", 0)) == kFormatVersion);
                ti.display_name = storage::from_utf8(json_str(j, "display_name"));
                ti.from_kind = storage::from_utf8(json_str(j, "kind"));
                ti.from_slot = static_cast<int>(json_int(j, "slot", 0));
                auto tr = j.find("trash");
                if (tr != j.end() && tr->is_object())
                {
                    std::wstring k = storage::from_utf8(json_str(*tr, "from_kind"));
                    int s = static_cast<int>(json_int(*tr, "from_slot", 0));
                    if (!k.empty()) ti.from_kind = k;
                    if (s > 0) ti.from_slot = s;
                    ti.deleted_at = storage::from_utf8(json_str(*tr, "deleted_at"));
                    ti.deleted_unix = json_int(*tr, "deleted_unix", 0);
                }
                auto sit = j.find("summary");
                if (sit != j.end() && sit->is_object())
                {
                    ti.saved_at = storage::from_utf8(json_str(j, "saved_at"));
                    ti.day = static_cast<int>(json_int(*sit, "day", 0));
                    ti.cycle = static_cast<int>(json_int(*sit, "cycle", 0));
                    ti.money = sit->contains("money") && (*sit)["money"].is_number() ? (*sit)["money"].get<double>() : 0.0;
                    ti.quota = sit->contains("quota") && (*sit)["quota"].is_number() ? (*sit)["quota"].get<double>() : 0.0;
                    ti.quota_earned = sit->contains("quota_earned") && (*sit)["quota_earned"].is_number() ? (*sit)["quota_earned"].get<double>() : 0.0;
                    ti.item_count = static_cast<int>(json_int(*sit, "item_count", 0));
                }
                if (!ti.valid && ti.display_name.empty())
                    ti.display_name = L"（损坏的存档）";
            }
            else
            {
                ti.display_name = L"（损坏的存档）";
            }
            // Fallback: parse kind/slot from file name deleted_YYYYMMDD_HHMMSS_<kind>_<NN>[_k].tjsave
            if (ti.from_kind.empty() || ti.from_slot == 0)
            {
                std::wstring n = fi.name;
                auto pm = n.find(L"_manual_");
                auto pa = n.find(L"_auto_");
                size_t p = std::wstring::npos;
                std::wstring k;
                if (pm != std::wstring::npos) { p = pm; k = L"manual"; }
                else if (pa != std::wstring::npos) { p = pa; k = L"auto"; }
                if (p != std::wstring::npos)
                {
                    int s = _wtoi(n.substr(p + k.size() + 2, 2).c_str());
                    if (s >= 1 && s <= 8)
                    {
                        ti.from_kind = k;
                        ti.from_slot = s;
                    }
                }
            }
            out.push_back(std::move(ti));
        }
        return out;
    }
}