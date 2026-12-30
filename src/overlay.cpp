#include "overlay.hpp"
#include "game.hpp"
#include "storage.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <shellapi.h>
#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_4.h>

#include "MinHook.h"
#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_dx12.h"
#include "imgui_impl_win32.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace overlay
{
    namespace
    {
        using PresentFn = HRESULT(WINAPI*)(IDXGISwapChain*, UINT, UINT);
        using ResizeBuffersFn = HRESULT(WINAPI*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
        using ExecuteCommandListsFn = void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);

        std::atomic<bool> g_ui_open{false};
        PresentFn g_orig_present = nullptr;
        ResizeBuffersFn g_orig_resize = nullptr;
        ExecuteCommandListsFn g_orig_exec = nullptr;

        // ---- window / input ----
        HWND g_hwnd = nullptr;
        WNDPROC g_orig_wndproc = nullptr;
        std::mutex g_input_mutex;
        struct InputEv
        {
            UINT msg;
            WPARAM wp;
            LPARAM lp;
        };
        std::vector<InputEv> g_input_queue;

        // ---- imgui ----
        bool g_imgui_created = false;
        int g_backend = 0; // 0 unknown, 1 dx11, 2 dx12
        float g_ui_scale = 1.0f;
        ImFont* g_font_regular = nullptr;
        ImFont* g_font_bold = nullptr;
        inline float px(float v) { return v * g_ui_scale; }

        // ---- d3d12 ----
        ID3D12Device* g_d12_device = nullptr;
        ID3D12DescriptorHeap* g_srv_heap = nullptr;
        UINT g_srv_inc = 0;
        int g_srv_next = 0;
        std::vector<int> g_srv_free;
        ID3D12DescriptorHeap* g_rtv_heap = nullptr;
        UINT g_rtv_inc = 0;
        ID3D12Resource* g_backbuffers[8] = {};
        IDXGISwapChain3* g_swapchain3 = nullptr;
        DXGI_FORMAT g_swap_format = DXGI_FORMAT_R8G8B8A8_UNORM;
        int g_buffer_count = 2;
        ID3D12CommandAllocator* g_cmd_alloc = nullptr;
        ID3D12GraphicsCommandList* g_cmd_list = nullptr;
        ID3D12CommandQueue* g_cmd_queue = nullptr;
        ID3D12Fence* g_fence = nullptr;
        HANDLE g_fence_event = nullptr;
        UINT64 g_fence_value = 0;
        bool g_d12_imgui_inited = false;
        bool g_d12_resources_inited = false;
        bool g_exec_hook_installed = false;

        // ---- d3d11 ----
        ID3D11Device* g_d11_device = nullptr;
        ID3D11DeviceContext* g_d11_ctx = nullptr;
        ID3D11RenderTargetView* g_d11_rtv = nullptr;
        ID3D11Texture2D* g_d11_bb = nullptr;

// ---- UI theme ----
        bool g_dark_theme = false; // default: light (white) theme

        inline ImU32 rgba(int r, int g, int b, int a = 255)
        {
            return IM_COL32(r, g, b, a);
        }

        inline ImU32 fade_col(ImU32 c, float f)
        {
            if (f < 0.0f) f = 0.0f;
            if (f > 1.0f) f = 1.0f;
            int r = (c >> IM_COL32_R_SHIFT) & 0xFF;
            int g = (c >> IM_COL32_G_SHIFT) & 0xFF;
            int b = (c >> IM_COL32_B_SHIFT) & 0xFF;
            int a = static_cast<int>(((c >> IM_COL32_A_SHIFT) & 0xFF) * f);
            return IM_COL32(r, g, b, a);
        }

        // Generic foreground / glass-tint ink: white in dark mode, near-black in light mode.
        inline ImU32 ink(int a)
        {
            if (a < 0) a = 0;
            if (a > 255) a = 255;
            return g_dark_theme ? IM_COL32(255, 255, 255, a) : IM_COL32(28, 28, 30, a);
        }

        inline ImVec4 vcol(ImU32 c)
        {
            return ImVec4(static_cast<float>((c >> IM_COL32_R_SHIFT) & 0xFF) / 255.0f,
                          static_cast<float>((c >> IM_COL32_G_SHIFT) & 0xFF) / 255.0f,
                          static_cast<float>((c >> IM_COL32_B_SHIFT) & 0xFF) / 255.0f,
                          static_cast<float>((c >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f);
        }

        // Theme-dependent palette (populated by apply_palette).
        ImU32 kTextPrimary = 0;
        ImU32 kTextSecondary = 0;
        ImU32 kTextTertiary = 0;
        ImU32 kTextDisabled = 0;
        ImU32 kAccentBlue = 0;
        ImU32 kAccentBlueText = 0;   // readable blue for labels / links
        ImU32 kAccentBlueLight = 0;  // readable blue for badge symbols
        ImU32 kAccentGreen = 0;
        ImU32 kAccentOrange = 0;
        ImU32 kAccentOrangeLight = 0;
        ImU32 kAccentRed = 0;
        ImU32 kDangerText = 0;
        ImU32 kDangerSub = 0;
        ImU32 kPanelBg = 0;
        ImU32 kPanelBorder = 0;
        ImU32 kPanelBorderInner = 0;
        ImU32 kPanelShadow = 0;
        ImU32 kGrainTint = 0;
        ImU32 kToastBg = 0;
        ImU32 kToastBorder = 0;
        ImU32 kToastShadow = 0;
        ImU32 kToastTitle = 0;
        ImU32 kToastDetail = 0;
        ImU32 kRowBg = 0;
        ImU32 kRowBgHover = 0;
        ImU32 kRowBorder = 0;
        ImU32 kRowBorderHover = 0;
        ImU32 kCardBg = 0;
        ImU32 kCardBorder = 0;
        ImU32 kWarnBg = 0;
        ImU32 kWarnBorder = 0;
        ImU32 kWarnText = 0;
        ImU32 kWarnSub = 0;
        ImU32 kBlueTintBg = 0;
        ImU32 kBlueTintBorder = 0;
        ImU32 kBlueTitle = 0;
        ImU32 kTabTrackBg = 0;
        ImU32 kTabTrackBorder = 0;
        ImU32 kTabActiveBg = 0;
        ImU32 kTabActiveBorder = 0;
        ImU32 kDialogBg = 0;
        ImU32 kDialogBorder = 0;
        ImU32 kDialogHighlight = 0;

        inline ImU32 tag_blue_text() { return g_dark_theme ? rgba(190, 235, 255, 250) : rgba(0, 102, 204, 250); }
        inline ImU32 tag_blue_bg() { return g_dark_theme ? rgba(10, 132, 255, 50) : rgba(0, 122, 255, 36); }
        inline ImU32 tag_blue_border() { return g_dark_theme ? rgba(10, 132, 255, 95) : rgba(0, 122, 255, 95); }
        inline ImU32 tag_green_text() { return g_dark_theme ? rgba(190, 245, 205, 250) : rgba(22, 116, 52, 250); }
        inline ImU32 tag_green_bg() { return g_dark_theme ? rgba(48, 209, 88, 46) : rgba(52, 199, 89, 40); }
        inline ImU32 tag_green_border() { return g_dark_theme ? rgba(48, 209, 88, 95) : rgba(36, 138, 61, 100); }
        inline ImU32 tag_orange_text() { return g_dark_theme ? rgba(255, 220, 170, 250) : rgba(160, 72, 0, 250); }
        inline ImU32 tag_orange_bg() { return g_dark_theme ? rgba(255, 159, 10, 44) : rgba(255, 149, 0, 36); }
        inline ImU32 tag_orange_border() { return g_dark_theme ? rgba(255, 159, 10, 85) : rgba(194, 82, 0, 90); }

        void apply_palette(bool dark)
        {
            g_dark_theme = dark;
            if (dark)
            {
                kTextPrimary = rgba(255, 255, 255, 242);
                kTextSecondary = rgba(255, 255, 255, 165);
                kTextTertiary = rgba(255, 255, 255, 108);
                kTextDisabled = rgba(255, 255, 255, 78);
                kAccentBlue = rgba(10, 132, 255, 255);
                kAccentBlueText = rgba(100, 185, 255, 255);
                kAccentBlueLight = rgba(100, 185, 255, 255);
                kAccentGreen = rgba(48, 209, 88, 255);
                kAccentOrange = rgba(255, 159, 10, 255);
                kAccentOrangeLight = rgba(255, 196, 110, 255);
                kAccentRed = rgba(255, 69, 58, 255);
                kDangerText = rgba(255, 130, 120, 242);
                kDangerSub = rgba(255, 110, 100, 230);
                kPanelBg = rgba(24, 27, 36, 243);
                kPanelBorder = rgba(255, 255, 255, 52);
                kPanelBorderInner = rgba(255, 255, 255, 15);
                kPanelShadow = IM_COL32(0, 0, 0, 18);
                kGrainTint = IM_COL32(255, 255, 255, 255);
                kToastBg = rgba(24, 27, 35, 238);
                kToastBorder = rgba(255, 255, 255, 48);
                kToastShadow = IM_COL32(0, 0, 0, 60);
                kToastTitle = rgba(255, 255, 255, 246);
                kToastDetail = rgba(255, 255, 255, 160);
                kRowBg = rgba(255, 255, 255, 16);
                kRowBgHover = rgba(255, 255, 255, 32);
                kRowBorder = rgba(255, 255, 255, 24);
                kRowBorderHover = rgba(255, 255, 255, 42);
                kCardBg = rgba(255, 255, 255, 14);
                kCardBorder = rgba(255, 255, 255, 26);
                kWarnBg = rgba(255, 159, 10, 26);
                kWarnBorder = rgba(255, 159, 10, 78);
                kWarnText = rgba(255, 210, 140, 250);
                kWarnSub = rgba(255, 255, 255, 150);
                kBlueTintBg = rgba(10, 132, 255, 30);
                kBlueTintBorder = rgba(10, 132, 255, 86);
                kBlueTitle = rgba(140, 200, 255, 230);
                kTabTrackBg = rgba(255, 255, 255, 15);
                kTabTrackBorder = rgba(255, 255, 255, 24);
                kTabActiveBg = rgba(255, 255, 255, 48);
                kTabActiveBorder = rgba(255, 255, 255, 46);
                kDialogBg = rgba(27, 30, 40, 252);
                kDialogBorder = rgba(255, 255, 255, 72);
                kDialogHighlight = rgba(255, 255, 255, 48);
            }
            else
            {
                kTextPrimary = rgba(28, 28, 30, 246);
                kTextSecondary = rgba(60, 60, 67, 190);
                kTextTertiary = rgba(60, 60, 67, 132);
                kTextDisabled = rgba(60, 60, 67, 92);
                kAccentBlue = rgba(0, 122, 255, 255);
                kAccentBlueText = rgba(0, 102, 204, 255);
                kAccentBlueLight = rgba(0, 102, 204, 255);
                kAccentGreen = rgba(36, 138, 61, 255);
                kAccentOrange = rgba(194, 82, 0, 255);
                kAccentOrangeLight = rgba(176, 76, 0, 255);
                kAccentRed = rgba(255, 59, 48, 255);
                kDangerText = rgba(215, 0, 21, 242);
                kDangerSub = rgba(190, 20, 30, 225);
                kPanelBg = rgba(249, 250, 252, 246);
                kPanelBorder = rgba(0, 0, 0, 42);
                kPanelBorderInner = rgba(255, 255, 255, 240);
                kPanelShadow = IM_COL32(0, 0, 0, 26);
                kGrainTint = IM_COL32(0, 0, 0, 255);
                kToastBg = rgba(252, 252, 254, 247);
                kToastBorder = rgba(0, 0, 0, 34);
                kToastShadow = IM_COL32(0, 0, 0, 44);
                kToastTitle = rgba(28, 28, 30, 246);
                kToastDetail = rgba(60, 60, 67, 186);
                kRowBg = rgba(0, 0, 0, 10);
                kRowBgHover = rgba(0, 0, 0, 20);
                kRowBorder = rgba(0, 0, 0, 22);
                kRowBorderHover = rgba(0, 0, 0, 40);
                kCardBg = rgba(0, 0, 0, 9);
                kCardBorder = rgba(0, 0, 0, 22);
                kWarnBg = rgba(255, 149, 0, 28);
                kWarnBorder = rgba(194, 82, 0, 90);
                kWarnText = rgba(170, 72, 0, 250);
                kWarnSub = rgba(60, 60, 67, 178);
                kBlueTintBg = rgba(0, 122, 255, 24);
                kBlueTintBorder = rgba(0, 122, 255, 100);
                kBlueTitle = rgba(0, 102, 204, 240);
                kTabTrackBg = rgba(0, 0, 0, 12);
                kTabTrackBorder = rgba(0, 0, 0, 20);
                kTabActiveBg = rgba(255, 255, 255, 252);
                kTabActiveBorder = rgba(0, 0, 0, 20);
                kDialogBg = rgba(253, 253, 254, 255);
                kDialogBorder = rgba(0, 0, 0, 38);
                kDialogHighlight = rgba(255, 255, 255, 255);
            }
        }

        enum class BtnStyle
        {
            Primary = 0,
            Secondary,
            Ghost,
            Danger,
            DangerGhost,
        };

        enum class Tab
        {
            Manual = 0,
            Auto = 1,
            Backup = 2,
        };

        enum class Modal
        {
            None = 0,
            SaveManual,
            ConfirmLoad,
            RenameSlot,
            ConfirmDelete,
            ConfirmRestoreTrash,
            ConfirmPermanentDelete,
            ConfirmClearTrash,
            Settings,
        };

        struct Toast
        {
            std::wstring title;
            std::wstring detail;
            game::MsgKind kind = game::MsgKind::Info;
            double born = 0.0;
        };

        struct UiState
        {
            Tab tab = Tab::Manual;
            Modal modal = Modal::None;
            bool modal_opened = false;
            const char* pending_open = nullptr;

            bool was_open = false;
            double open_time = -100.0;
            bool reset_scroll = false;
            bool action_pending = false;
            double action_pending_since = -100.0;

            int save_slot = 0;
            int rename_slot = 0;
            std::wstring pending_name;

            std::wstring load_kind;
            int load_slot = 0;
            bool load_is_backup = false;
            std::wstring load_backup_file;

            std::wstring del_kind;
            int del_slot = 0;

            std::wstring restore_file;
            std::wstring restore_kind;
            int restore_slot = 0;
            std::wstring restore_name;
            std::string restore_summary;

            std::wstring perm_file;
            bool perm_is_trash = false;

            char name_buf[256] = {};

            game::SlotMeta manual[9];
            game::SlotMeta autos[9];
            std::vector<game::BackupItem> backups;
            std::vector<game::TrashItem> trash;
            double last_meta_refresh = -100.0;
            double last_backup_refresh = -100.0;

            uint64_t last_seen_seq = 0;
            std::vector<Toast> toasts;
        };
        UiState g_ui;

        const char* kPopupSave = "保存手动存档##savekit_save";
        const char* kPopupLoad = "确认读取##savekit_load";
        const char* kPopupRename = "重命名##savekit_rename";
        const char* kPopupDelete = "删除存档##savekit_delete";
        const char* kPopupRestore = "还原存档##savekit_restore";
        const char* kPopupPerm = "永久删除##savekit_perm";
        const char* kPopupClear = "清空回收站##savekit_clear";
        const char* kPopupSettings = "设置##savekit_settings";

        const char* popup_id_for(Modal m)
        {
            switch (m)
            {
            case Modal::SaveManual: return kPopupSave;
            case Modal::ConfirmLoad: return kPopupLoad;
            case Modal::RenameSlot: return kPopupRename;
            case Modal::ConfirmDelete: return kPopupDelete;
            case Modal::ConfirmRestoreTrash: return kPopupRestore;
            case Modal::ConfirmPermanentDelete: return kPopupPerm;
            case Modal::ConfirmClearTrash: return kPopupClear;
            case Modal::Settings: return kPopupSettings;
            default: return "";
            }
        }

        std::string u8(const std::wstring& w) { return storage::to_utf8(w); }

        std::wstring format_money(double v)
        {
            wchar_t buf[64];
            if (std::fabs(v - std::round(v)) < 0.005)
                swprintf_s(buf, L"%.0f", v);
            else
                swprintf_s(buf, L"%.2f", v);
            return buf;
        }

        std::string fmt_summary(int day, int cycle, double money, double quota_earned, double quota, int items)
        {
            char buf[256];
            snprintf(buf, sizeof(buf), "第 %d 天 · 第 %d 班 · 资金 %s · 配额 %s/%s · 物品 %d",
                     day, cycle, u8(format_money(money)).c_str(),
                     u8(format_money(quota_earned)).c_str(), u8(format_money(quota)).c_str(), items);
            return buf;
        }

        std::wstring limit_chars_w(const std::wstring& w, size_t max_chars)
        {
            if (w.size() <= max_chars) return w;
            return w.substr(0, max_chars);
        }

        // ---- drawing primitives ----
        ImFont* font_regular()
        {
            return g_font_regular ? g_font_regular : ImGui::GetFont();
        }
        ImFont* font_bold()
        {
            return g_font_bold ? g_font_bold : ImGui::GetFont();
        }

        float text_w(ImFont* font, float size, const char* text)
        {
            if (!font) font = ImGui::GetFont();
            if (!text) return 0.0f;
            return font->CalcTextSizeA(size, FLT_MAX, 0.0f, text).x;
        }

        std::string ellipsize(ImFont* font, float size, const std::string& s, float maxw)
        {
            if (maxw <= 0.0f) return "";
            if (text_w(font, size, s.c_str()) <= maxw) return s;
            static const std::string kEll = "…";
            std::string t = s;
            while (!t.empty())
            {
                t.pop_back();
                while (!t.empty() && (static_cast<unsigned char>(t.back()) & 0xC0) == 0x80)
                    t.pop_back();
                std::string cand = t + kEll;
                if (text_w(font, size, cand.c_str()) <= maxw)
                    return cand;
            }
            return kEll;
        }

        float pill_width(const char* label, float font_px = 0.0f, float padx = 0.0f)
        {
            if (font_px <= 0.0f) font_px = px(13.0f);
            if (padx <= 0.0f) padx = px(14.0f);
            return text_w(font_bold(), font_px, label) + padx * 2.0f;
        }

        bool pill_button_at(const char* id, const char* label, ImVec2 pos, ImVec2 size, BtnStyle style, bool enabled = true)
        {
            ImGui::PushID(id);
            ImGui::SetCursorScreenPos(pos);
            bool pressed = ImGui::InvisibleButton("##b", size);
            bool hovered = enabled && ImGui::IsItemHovered();
            bool held = enabled && ImGui::IsItemActive();
            ImGui::PopID();
            if (!enabled) pressed = false;

            ImU32 bg = 0, border = 0, textc = kTextPrimary;
            switch (style)
            {
            case BtnStyle::Primary:
                bg = held ? rgba(0, 92, 196, 255) : (hovered ? (g_dark_theme ? rgba(30, 145, 255, 255) : rgba(20, 140, 255, 255)) : kAccentBlue);
                border = g_dark_theme ? rgba(120, 190, 255, 90) : rgba(0, 72, 160, 70);
                textc = rgba(255, 255, 255, 250);
                break;
            case BtnStyle::Secondary:
                bg = held ? ink(36) : (hovered ? ink(28) : ink(16));
                border = ink(42);
                textc = ink(235);
                break;
            case BtnStyle::Ghost:
                bg = hovered ? ink(20) : (held ? ink(28) : 0);
                border = 0;
                textc = ink(208);
                break;
            case BtnStyle::Danger:
                bg = held ? rgba(196, 36, 28, 255) : (hovered ? rgba(255, 82, 72, 255) : rgba(255, 59, 48, 240));
                border = g_dark_theme ? rgba(255, 140, 130, 95) : rgba(190, 20, 20, 70);
                textc = rgba(255, 255, 255, 250);
                break;
            case BtnStyle::DangerGhost:
                bg = hovered ? fade_col(kAccentRed, 0.16f) : (held ? fade_col(kAccentRed, 0.24f) : 0);
                border = fade_col(kAccentRed, 0.30f);
                textc = kDangerText;
                break;
            }
            if (!enabled)
            {
                bg = ink(10);
                border = ink(15);
                textc = ink(78);
            }

            ImDrawList* dl = ImGui::GetWindowDrawList();
            float rnd = size.y * 0.5f;
            if (bg) dl->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + size.y), bg, rnd);
            if (border) dl->AddRect(pos, ImVec2(pos.x + size.x, pos.y + size.y), border, rnd, 1.0f);
            float fs = px(13.0f);
            ImFont* f = font_bold();
            float tw = text_w(f, fs, label);
            ImVec2 tp(pos.x + (size.x - tw) * 0.5f, pos.y + (size.y - fs) * 0.5f - px(0.5f));
            dl->AddText(f, fs, tp, textc, label);
            return pressed;
        }

        float draw_tag(ImDrawList* dl, float x, float y, const char* text, ImU32 textc, ImU32 bg, ImU32 border = 0)
        {
            float fs = px(10.5f);
            ImFont* f = font_bold();
            float w = text_w(f, fs, text) + px(14.0f);
            float h = px(20.0f);
            float rnd = h * 0.5f;
            if (bg) dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), bg, rnd);
            if (border) dl->AddRect(ImVec2(x, y), ImVec2(x + w, y + h), border, rnd, 1.0f);
            dl->AddText(f, fs, ImVec2(x + px(7.0f), y + (h - fs) * 0.5f - px(0.5f)), textc, text);
            return w;
        }

        void draw_glass_window(ImDrawList* dl, ImVec2 p0, ImVec2 p1, float rounding)
        {
            for (int i = 4; i >= 1; --i)
            {
                float e = px(3.0f * i);
                dl->AddRectFilled(ImVec2(p0.x - e, p0.y - e + px(5.0f)),
                                  ImVec2(p1.x + e, p1.y + e + px(9.0f)), fade_col(kPanelShadow, 0.35f + 0.15f * (4 - i)), rounding + e);
            }
            dl->AddRectFilled(p0, p1, kPanelBg, rounding);
            dl->AddRect(p0, p1, kPanelBorder, rounding, px(1.2f));
            dl->AddRect(ImVec2(p0.x + px(1.0f), p0.y + px(1.0f)),
                        ImVec2(p1.x - px(1.0f), p1.y - px(1.0f)), kPanelBorderInner, rounding - px(1.0f), px(1.0f));
            // Subtle frosted grain (deterministic pseudo-random dots).
            uint32_t seed = 0x9E3779B9u;
            int gr = (kGrainTint >> IM_COL32_R_SHIFT) & 0xFF;
            int gg = (kGrainTint >> IM_COL32_G_SHIFT) & 0xFF;
            int gb = (kGrainTint >> IM_COL32_B_SHIFT) & 0xFF;
            for (int i = 0; i < 180; ++i)
            {
                seed = seed * 1664525u + 1013904223u;
                float gx = p0.x + px(18.0f) + static_cast<float>((seed >> 8) & 0xFFFF) / 65535.0f * (p1.x - p0.x - px(36.0f));
                seed = seed * 1664525u + 1013904223u;
                float gy = p0.y + px(18.0f) + static_cast<float>((seed >> 8) & 0xFFFF) / 65535.0f * (p1.y - p0.y - px(36.0f));
                float a = (g_dark_theme ? 6.0f : 3.0f) + static_cast<float>(seed & 0xFF) / 255.0f * (g_dark_theme ? 9.0f : 5.0f);
                dl->AddRectFilled(ImVec2(gx, gy), ImVec2(gx + px(1.4f), gy + px(1.4f)), IM_COL32(gr, gg, gb, static_cast<int>(a)));
            }
        }

        void draw_soft_card(ImDrawList* dl, ImVec2 p0, ImVec2 p1, ImU32 bg, ImU32 border, float rounding)
        {
            dl->AddRectFilled(p0, p1, bg, rounding);
            if (border) dl->AddRect(p0, p1, border, rounding, 1.0f);
        }

        // ---- data refresh ----
        void refresh_metas()
        {
            for (int i = 1; i <= 8; ++i)
            {
                g_ui.manual[i] = game::read_slot_meta(L"manual", i);
                g_ui.autos[i] = game::read_slot_meta(L"auto", i);
            }
            g_ui.last_meta_refresh = ImGui::GetTime();
        }

        void refresh_backup_lists()
        {
            g_ui.backups = game::list_backups();
            g_ui.trash = game::list_trash();
            g_ui.last_backup_refresh = ImGui::GetTime();
        }

        bool can_use_now(const game::Status& st)
        {
            return !st.busy && !g_ui.action_pending && st.found && st.in_lobby && st.is_host && !st.gate_open;
        }

        bool base_ready(const game::Status& st)
        {
            return !st.busy && !g_ui.action_pending;
        }

        void push_toast(const std::wstring& title, const std::wstring& detail, game::MsgKind kind, double now)
        {
            if (title.empty() && detail.empty()) return;
            Toast t;
            t.title = title.empty() ? detail : title;
            t.detail = title.empty() ? L"" : detail;
            t.kind = kind;
            t.born = now;
            if (g_ui.toasts.size() >= 3)
                g_ui.toasts.erase(g_ui.toasts.begin());
            g_ui.toasts.push_back(std::move(t));
        }

        void poll_events(const game::Status& st, bool ui_open, double now)
        {
            if (st.message_seq != g_ui.last_seen_seq)
            {
                g_ui.last_seen_seq = st.message_seq;
                push_toast(st.message_title, st.message_detail, st.message_kind, now);
                g_ui.action_pending = false;
                refresh_metas();
                refresh_backup_lists();
            }
            if (g_ui.action_pending && now - g_ui.action_pending_since > 8.0)
                g_ui.action_pending = false;
            if (ui_open)
            {
                if (now - g_ui.last_meta_refresh > 0.75)
                    refresh_metas();
                if (g_ui.tab == Tab::Backup && now - g_ui.last_backup_refresh > 1.0)
                    refresh_backup_lists();
            }
        }

        void submit_ui_action(const game::Action& a, double now)
        {
            g_ui.action_pending = true;
            g_ui.action_pending_since = now;
            game::submit_action(a);
        }

        void open_modal(Modal m)
        {
            g_ui.modal = m;
            g_ui.modal_opened = false;
            g_ui.pending_open = popup_id_for(m);
        }

        void close_modal()
        {
            g_ui.modal = Modal::None;
            g_ui.modal_opened = false;
            g_ui.pending_open = nullptr;
        }

        void reset_name_buffer(const std::wstring& prefill)
        {
            std::string s = u8(prefill);
            strncpy_s(g_ui.name_buf, sizeof(g_ui.name_buf), s.c_str(), _TRUNCATE);
        }

        std::wstring current_name_trimmed()
        {
            std::wstring w = storage::from_utf8(g_ui.name_buf);
            size_t b = 0, e = w.size();
            while (b < e && iswspace(w[b])) ++b;
            while (e > b && iswspace(w[e - 1])) --e;
            w = w.substr(b, e - b);
            w = limit_chars_w(w, 24);
            return w;
        }

        // ---- toast drawing (independent of main window) ----
        void draw_toasts()
        {
            double now = ImGui::GetTime();
            ImDrawList* fg = ImGui::GetForegroundDrawList();
            ImVec2 disp = ImGui::GetIO().DisplaySize;
            float margin = px(24.0f);
            float w = px(360.0f);
            float y = disp.y - margin;
            for (int i = static_cast<int>(g_ui.toasts.size()) - 1; i >= 0; --i)
            {
                const Toast& t = g_ui.toasts[i];
                double age = now - t.born;
                double dur = t.kind == game::MsgKind::Error ? 5.2 : 3.6;
                double fade = 0.35;
                if (age > dur + fade || age < 0.0) continue;
                float alpha = 1.0f;
                float offset = 0.0f;
                if (age < 0.22)
                {
                    float k = static_cast<float>(age / 0.22);
                    float e = 1.0f - (1.0f - k) * (1.0f - k) * (1.0f - k);
                    offset = (1.0f - e) * px(46.0f);
                    alpha = e;
                }
                else if (age > dur)
                {
                    float k = static_cast<float>((age - dur) / fade);
                    alpha = 1.0f - k;
                    offset = k * px(30.0f);
                }
                if (alpha <= 0.0f) continue;

                std::string title = u8(t.title);
                std::string detail = u8(t.detail);
                float title_fs = px(14.0f);
                float detail_fs = px(11.5f);
                float text_area_w = w - px(72.0f);
                title = ellipsize(font_bold(), title_fs, title, text_area_w);
                if (!detail.empty())
                    detail = ellipsize(font_regular(), detail_fs, detail, text_area_w);
                float h = detail.empty() ? px(56.0f) : px(70.0f);
                float x0 = disp.x - margin - w + offset;
                float y1 = y;
                float y0 = y1 - h;

                // shadow + glass body
                fg->AddRectFilled(ImVec2(x0 - px(2.0f), y0 + px(3.0f)), ImVec2(x0 + w + px(2.0f), y1 + px(7.0f)),
                                  fade_col(kToastShadow, alpha), px(18.0f));
                fg->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + w, y1),
                                  fade_col(kToastBg, alpha), px(16.0f));
                fg->AddRect(ImVec2(x0, y0), ImVec2(x0 + w, y1),
                            fade_col(kToastBorder, alpha), px(16.0f), px(1.0f));

                ImU32 accent = t.kind == game::MsgKind::Error ? kAccentRed
                               : (t.kind == game::MsgKind::Success ? kAccentGreen : kAccentBlue);
                ImVec2 ic(x0 + px(31.0f), y0 + h * 0.5f);
                fg->AddCircleFilled(ic, px(15.0f), fade_col(accent, alpha * 0.20f), 24);
                fg->AddCircle(ic, px(15.0f), fade_col(accent, alpha * 0.75f), 24, px(1.5f));
                ImU32 sym = fade_col(accent, alpha);
                if (t.kind == game::MsgKind::Success)
                {
                    fg->AddLine(ImVec2(ic.x - px(5.0f), ic.y + px(0.5f)), ImVec2(ic.x - px(1.5f), ic.y + px(4.0f)), sym, px(2.2f));
                    fg->AddLine(ImVec2(ic.x - px(1.5f), ic.y + px(4.0f)), ImVec2(ic.x + px(5.5f), ic.y - px(4.0f)), sym, px(2.2f));
                }
                else if (t.kind == game::MsgKind::Error)
                {
                    fg->AddLine(ImVec2(ic.x, ic.y - px(5.5f)), ImVec2(ic.x, ic.y + px(1.0f)), sym, px(2.2f));
                    fg->AddCircleFilled(ImVec2(ic.x, ic.y + px(4.8f)), px(1.4f), sym, 8);
                }
                else
                {
                    fg->AddCircleFilled(ImVec2(ic.x, ic.y - px(4.5f)), px(1.5f), sym, 8);
                    fg->AddLine(ImVec2(ic.x, ic.y - px(1.0f)), ImVec2(ic.x, ic.y + px(5.5f)), sym, px(2.2f));
                }

                float tx = x0 + px(56.0f);
                if (detail.empty())
                {
                    fg->AddText(font_bold(), title_fs, ImVec2(tx, y0 + (h - title_fs) * 0.5f - px(0.5f)),
                                fade_col(kToastTitle, alpha), title.c_str());
                }
                else
                {
                    fg->AddText(font_bold(), title_fs, ImVec2(tx, y0 + px(12.0f)),
                                fade_col(kToastTitle, alpha), title.c_str());
                    fg->AddText(font_regular(), detail_fs, ImVec2(tx, y0 + px(37.0f)),
                                fade_col(kToastDetail, alpha), detail.c_str());
                }
                y = y0 - px(10.0f);
            }
            // prune expired
            for (auto it = g_ui.toasts.begin(); it != g_ui.toasts.end();)
            {
                double dur = it->kind == game::MsgKind::Error ? 5.2 : 3.6;
                if (now - it->born > dur + 0.5)
                    it = g_ui.toasts.erase(it);
                else
                    ++it;
            }
        }

        // ---- slot row ----
        int latest_slot_of(bool is_auto)
        {
            int best = 0;
            int64_t best_t = -1;
            for (int i = 1; i <= 8; ++i)
            {
                const game::SlotMeta& m = is_auto ? g_ui.autos[i] : g_ui.manual[i];
                if (!m.exists || !m.valid) continue;
                if (m.saved_unix > best_t)
                {
                    best_t = m.saved_unix;
                    best = i;
                }
            }
            return best;
        }

        void draw_slot_row(bool is_auto, int idx, const game::Status& st, ImVec2 row_pos, float row_w, double now,
                           int latest_slot)
        {
            const game::SlotMeta& m = is_auto ? g_ui.autos[idx] : g_ui.manual[idx];
            ImDrawList* dl = ImGui::GetWindowDrawList();
            ImGui::PushID((is_auto ? 1000 : 2000) + idx);

            bool occupied = m.exists && m.valid;
            bool empty = !m.exists;
            float h = occupied ? px(88.0f) : px(66.0f);
            ImVec2 p0 = row_pos;
            ImVec2 p1(row_pos.x + row_w, row_pos.y + h);
            bool row_hover = ImGui::IsMouseHoveringRect(p0, p1, true);
            ImU32 bg = row_hover ? kRowBgHover : kRowBg;
            ImU32 border = row_hover ? kRowBorderHover : kRowBorder;
            draw_soft_card(dl, p0, p1, bg, border, px(16.0f));

            ImU32 accent = is_auto ? kAccentOrange : kAccentBlue;
            ImU32 accentlight = is_auto ? kAccentOrangeLight : kAccentBlueLight;
            // badge
            ImVec2 b0(p0.x + px(14.0f), p0.y + (h - px(44.0f)) * 0.5f);
            ImVec2 b1(b0.x + px(44.0f), b0.y + px(44.0f));
            dl->AddRectFilled(b0, b1, fade_col(accent, empty ? 0.07f : 0.14f), px(12.0f));
            dl->AddRect(b0, b1, fade_col(accent, empty ? 0.20f : 0.42f), px(12.0f), px(1.0f));
            {
                char num[8];
                snprintf(num, sizeof(num), "%02d", idx);
                float fs = px(16.0f);
                float tw = text_w(font_bold(), fs, num);
                dl->AddText(font_bold(), fs, ImVec2(b0.x + (px(44.0f) - tw) * 0.5f, b0.y + (px(44.0f) - fs) * 0.5f - px(0.5f)),
                            empty ? fade_col(accentlight, 0.45f) : accentlight, num);
            }

            float tx = p0.x + px(70.0f);
            bool can_use = can_use_now(st);
            bool ready = base_ready(st);
            std::string title;
            std::string summary;
            std::string timestr;

            if (occupied)
            {
                title = u8(m.display_name);
                if (title.empty()) title = is_auto ? "自动存档" : "未命名存档";
                summary = fmt_summary(m.day, m.cycle, m.money, m.quota_earned, m.quota, m.item_count);
                timestr = u8(m.saved_at);
            }
            else if (!empty)
            {
                title = "损坏的存档";
                summary = "文件损坏或版本不匹配，无法读取";
            }
            else
            {
                title = "空栏位";
                summary = is_auto ? "暂无自动存档 · 从航班返回大厅时自动写入" : "暂无存档 · 点击右侧保存当前进度";
            }

            // Actions geometry (computed first so the title + tags never overlap buttons)
            const float btn_h = px(32.0f);
            const float gap = px(8.0f);
            const float btn_fs = px(12.5f);
            const float btn_pad = px(12.0f);
            auto btn_w = [&](const char* label) { return text_w(font_bold(), btn_fs, label) + btn_pad * 2.0f; };
            float buttons_reserve = 0.0f;
            if (!is_auto)
            {
                if (occupied)
                    buttons_reserve = btn_w("删除") + btn_w("重命名") + btn_w("覆盖保存") + btn_w("读取") + gap * 3.0f + px(14.0f);
                else if (empty)
                    buttons_reserve = btn_w("保存当前进度") + px(14.0f);
                else
                    buttons_reserve = btn_w("删除") + btn_w("覆盖保存") + gap + px(14.0f);
            }
            else
            {
                if (occupied)
                    buttons_reserve = btn_w("删除") + btn_w("读取") + gap + px(14.0f);
                else if (!empty)
                    buttons_reserve = btn_w("删除") + px(14.0f);
            }

            // Title + tags
            float title_fs = occupied ? px(16.0f) : px(14.5f);
            ImU32 title_col = occupied ? kTextPrimary : (empty ? kTextSecondary : kDangerText);
            float title_y = occupied ? p0.y + px(13.0f) : p0.y + px(12.0f);
            float tag_fs = px(10.5f);
            float tag_reserve = 0.0f;
            char pb[40] = {};
            if (occupied)
            {
                if (idx == latest_slot) tag_reserve += text_w(font_bold(), tag_fs, "最新") + px(14.0f) + px(6.0f);
                if (!st.source_kind.empty() && st.source_kind == (is_auto ? L"auto" : L"manual") && st.source_slot == idx)
                    tag_reserve += text_w(font_bold(), tag_fs, "当前") + px(14.0f) + px(6.0f);
                if (m.players > 1)
                {
                    snprintf(pb, sizeof(pb), "联机 · %d 人", m.players);
                    tag_reserve += text_w(font_bold(), tag_fs, pb) + px(14.0f) + px(6.0f);
                }
            }
            float max_title_w = row_w - px(70.0f) - buttons_reserve - tag_reserve - px(10.0f);
            if (max_title_w < px(100.0f)) max_title_w = px(100.0f);
            std::string title_disp = ellipsize(font_bold(), title_fs, title, max_title_w);
            dl->AddText(font_bold(), title_fs, ImVec2(tx, title_y), title_col, title_disp.c_str());
            float tag_x = tx + text_w(font_bold(), title_fs, title_disp.c_str()) + px(10.0f);
            float tag_y = title_y + px(1.0f);
            if (occupied)
            {
                if (idx == latest_slot)
                    tag_x += draw_tag(dl, tag_x, tag_y, "最新", tag_blue_text(), tag_blue_bg(), tag_blue_border()) + px(6.0f);
                if (!st.source_kind.empty() && st.source_kind == (is_auto ? L"auto" : L"manual") && st.source_slot == idx)
                    tag_x += draw_tag(dl, tag_x, tag_y, "当前", tag_green_text(), tag_green_bg(), tag_green_border()) + px(6.0f);
                if (m.players > 1)
                    tag_x += draw_tag(dl, tag_x, tag_y, pb, tag_orange_text(), tag_orange_bg(), tag_orange_border()) + px(6.0f);
            }

            // Summary + time
            float sum_fs = occupied ? px(12.5f) : px(12.0f);
            float sum_max_w = row_w - px(70.0f) - buttons_reserve - px(14.0f);
            if (sum_max_w < px(100.0f)) sum_max_w = px(100.0f);
            std::string sum_disp = ellipsize(font_regular(), sum_fs, summary, sum_max_w);
            float sum_y = title_y + (occupied ? px(27.0f) : px(26.0f));
            dl->AddText(font_regular(), sum_fs, ImVec2(tx, sum_y),
                        occupied ? kTextSecondary : (empty ? kTextTertiary : kDangerSub), sum_disp.c_str());
            if (occupied && !timestr.empty())
            {
                float time_fs = px(11.0f);
                std::string ts = "保存于 " + timestr;
                dl->AddText(font_regular(), time_fs, ImVec2(tx, p0.y + px(65.0f)), kTextTertiary, ts.c_str());
            }

            // Actions (right aligned)
            float bx = p1.x - px(14.0f);
            float by = p0.y + (h - btn_h) * 0.5f;

            auto place = [&](const char* id, const char* label, BtnStyle style, bool enabled) -> bool {
                float bw = text_w(font_bold(), btn_fs, label) + btn_pad * 2.0f;
                bx -= bw;
                bool clicked = pill_button_at(id, label, ImVec2(bx, by), ImVec2(bw, btn_h), style, enabled);
                bx -= gap;
                return clicked;
            };

            if (!is_auto)
            {
                if (occupied)
                {
                    if (place("del", "删除", BtnStyle::DangerGhost, ready))
                    {
                        g_ui.del_kind = L"manual";
                        g_ui.del_slot = idx;
                        open_modal(Modal::ConfirmDelete);
                    }
                    if (place("ren", "重命名", BtnStyle::Ghost, ready))
                    {
                        g_ui.rename_slot = idx;
                        reset_name_buffer(m.display_name);
                        open_modal(Modal::RenameSlot);
                    }
                    if (place("save", "覆盖保存", BtnStyle::Secondary, can_use))
                    {
                        g_ui.save_slot = idx;
                        reset_name_buffer(m.display_name.empty() ? game::default_slot_name(L"manual", idx) : m.display_name);
                        open_modal(Modal::SaveManual);
                    }
                    if (place("load", "读取", BtnStyle::Primary, can_use))
                    {
                        g_ui.load_kind = L"manual";
                        g_ui.load_slot = idx;
                        g_ui.load_is_backup = false;
                        open_modal(Modal::ConfirmLoad);
                    }
                }
                else if (empty)
                {
                    if (place("save", "保存当前进度", BtnStyle::Primary, can_use))
                    {
                        g_ui.save_slot = idx;
                        reset_name_buffer(game::default_slot_name(L"manual", idx));
                        open_modal(Modal::SaveManual);
                    }
                }
                else
                {
                    if (place("del", "删除", BtnStyle::DangerGhost, ready))
                    {
                        g_ui.del_kind = L"manual";
                        g_ui.del_slot = idx;
                        open_modal(Modal::ConfirmDelete);
                    }
                    if (place("save", "覆盖保存", BtnStyle::Secondary, can_use))
                    {
                        g_ui.save_slot = idx;
                        reset_name_buffer(game::default_slot_name(L"manual", idx));
                        open_modal(Modal::SaveManual);
                    }
                }
            }
            else
            {
                if (occupied)
                {
                    if (place("del", "删除", BtnStyle::DangerGhost, ready))
                    {
                        g_ui.del_kind = L"auto";
                        g_ui.del_slot = idx;
                        open_modal(Modal::ConfirmDelete);
                    }
                    if (place("load", "读取", BtnStyle::Primary, can_use))
                    {
                        g_ui.load_kind = L"auto";
                        g_ui.load_slot = idx;
                        g_ui.load_is_backup = false;
                        open_modal(Modal::ConfirmLoad);
                    }
                }
                else if (!empty)
                {
                    if (place("del", "删除", BtnStyle::DangerGhost, ready))
                    {
                        g_ui.del_kind = L"auto";
                        g_ui.del_slot = idx;
                        open_modal(Modal::ConfirmDelete);
                    }
                }
            }
            ImGui::PopID();
        }

        float draw_list_tab(const game::Status& st, ImVec2 origin, float content_w, float content_h)
        {
            float y = origin.y;
            int latest = latest_slot_of(g_ui.tab == Tab::Auto);
            int order[8];
            for (int i = 0; i < 8; ++i) order[i] = i + 1;
            if (g_ui.tab == Tab::Auto)
            {
                std::sort(order, order + 8, [&](int a, int b) {
                    const game::SlotMeta& ma = g_ui.autos[a];
                    const game::SlotMeta& mb = g_ui.autos[b];
                    if (ma.exists != mb.exists) return ma.exists && ma.valid;
                    if (!ma.exists) return a < b;
                    return ma.saved_unix > mb.saved_unix;
                });
            }
            for (int i = 0; i < 8; ++i)
            {
                int slot = order[i];
                const game::SlotMeta& m = g_ui.tab == Tab::Auto ? g_ui.autos[slot] : g_ui.manual[slot];
                float h = (m.exists && m.valid) ? px(88.0f) : px(66.0f);
                draw_slot_row(g_ui.tab == Tab::Auto, slot, st, ImVec2(origin.x, y), content_w, ImGui::GetTime(), latest);
                y += h + px(8.0f);
            }
            return y - origin.y;
        }

        void draw_backup_row_backup(const game::BackupItem& b, const game::Status& st, ImVec2 row_pos, float row_w)
        {
            ImDrawList* dl = ImGui::GetWindowDrawList();
            ImGui::PushID(b.file_name.c_str());
            float h = px(68.0f);
            ImVec2 p0 = row_pos;
            ImVec2 p1(row_pos.x + row_w, row_pos.y + h);
            bool hover = ImGui::IsMouseHoveringRect(p0, p1, true);
            draw_soft_card(dl, p0, p1, hover ? kRowBgHover : kRowBg,
                           hover ? kRowBorderHover : kRowBorder, px(14.0f));

            ImU32 accent = kAccentOrange;
            ImU32 accentlight = kAccentOrangeLight;
            ImVec2 b0(p0.x + px(12.0f), p0.y + px(14.0f));
            ImVec2 b1(b0.x + px(40.0f), b0.y + px(40.0f));
            dl->AddRectFilled(b0, b1, fade_col(accent, 0.16f), px(11.0f));
            dl->AddRect(b0, b1, fade_col(accent, 0.40f), px(11.0f), 1.0f);
            const char* sym = "旧";
            {
                float fs = px(14.0f);
                float tw = text_w(font_bold(), fs, sym);
                dl->AddText(font_bold(), fs, ImVec2(b0.x + (px(40.0f) - tw) * 0.5f, b0.y + (px(40.0f) - fs) * 0.5f - px(0.5f)),
                            accentlight, sym);
            }

            float tx = p0.x + px(64.0f);
            std::wstring ok = b.original_kind == L"auto" ? L"自动档" : L"手动档";
            std::string title = "覆盖前旧档备份 · " + u8(ok) + " " + std::to_string(b.original_slot);
            if (!b.valid) title += "（损坏）";
            std::string timestr = u8(b.saved_at);
            if (timestr.empty()) timestr = u8(b.file_name);
            else title += " · " + timestr;
            std::string sum = b.valid ? fmt_summary(b.day, b.cycle, b.money, b.quota_earned, b.quota, b.item_count)
                                      : "文件损坏或版本不匹配，无法读取";
            dl->AddText(font_bold(), px(14.5f), ImVec2(tx, p0.y + px(12.0f)), b.valid ? kTextPrimary : kDangerText,
                        ellipsize(font_bold(), px(14.5f), title, row_w - px(70.0f) - px(250.0f)).c_str());
            dl->AddText(font_regular(), px(12.0f), ImVec2(tx, p0.y + px(38.0f)),
                        b.valid ? kTextSecondary : kDangerSub,
                        ellipsize(font_regular(), px(12.0f), sum, row_w - px(70.0f) - px(250.0f)).c_str());

            const float btn_h = px(30.0f);
            const float gap = px(8.0f);
            const float bfs = px(12.0f);
            const float bpad = px(12.0f);
            float bx = p1.x - px(12.0f);
            float by = p0.y + (h - btn_h) * 0.5f;
            auto place = [&](const char* id, const char* label, BtnStyle style, bool enabled) -> bool {
                float bw = text_w(font_bold(), bfs, label) + bpad * 2.0f;
                bx -= bw;
                bool clicked = pill_button_at(id, label, ImVec2(bx, by), ImVec2(bw, btn_h), style, enabled);
                bx -= gap;
                return clicked;
            };
            if (place("del", "永久删除", BtnStyle::DangerGhost, base_ready(st)))
            {
                g_ui.perm_file = b.file_name;
                g_ui.perm_is_trash = false;
                open_modal(Modal::ConfirmPermanentDelete);
            }
            if (place("load", "读取此备份", BtnStyle::Primary, can_use_now(st) && b.valid))
            {
                g_ui.load_kind = L"backup";
                g_ui.load_slot = 0;
                g_ui.load_is_backup = true;
                g_ui.load_backup_file = b.file_name;
                open_modal(Modal::ConfirmLoad);
            }
            ImGui::PopID();
        }

        void draw_backup_row_trash(const game::TrashItem& t, const game::Status& st, ImVec2 row_pos, float row_w)
        {
            ImDrawList* dl = ImGui::GetWindowDrawList();
            ImGui::PushID(t.file_name.c_str());
            float h = px(68.0f);
            ImVec2 p0 = row_pos;
            ImVec2 p1(row_pos.x + row_w, row_pos.y + h);
            bool hover = ImGui::IsMouseHoveringRect(p0, p1, true);
            draw_soft_card(dl, p0, p1, hover ? kRowBgHover : kRowBg,
                           hover ? kRowBorderHover : kRowBorder, px(14.0f));

            ImVec2 b0(p0.x + px(12.0f), p0.y + px(14.0f));
            ImVec2 b1(b0.x + px(40.0f), b0.y + px(40.0f));
            dl->AddRectFilled(b0, b1, fade_col(kAccentRed, 0.16f), px(11.0f));
            dl->AddRect(b0, b1, fade_col(kAccentRed, 0.42f), px(11.0f), px(1.0f));
            {
                const char* sym = "删";
                float fs = px(14.0f);
                float tw = text_w(font_bold(), fs, sym);
                dl->AddText(font_bold(), fs, ImVec2(b0.x + (px(40.0f) - tw) * 0.5f, b0.y + (px(40.0f) - fs) * 0.5f - px(0.5f)),
                            kDangerText, sym);
            }

            float tx = p0.x + px(64.0f);
            std::wstring ok = t.from_kind == L"auto" ? L"自动档" : L"手动档";
            std::string slot_txt = t.from_slot >= 1 ? u8(ok) + " " + std::to_string(t.from_slot) : "未知栏位";
            std::string title = (t.display_name.empty() ? "（损坏的存档）" : u8(t.display_name)) + "  ·  原 " + slot_txt;
            std::string sum;
            if (t.valid)
                sum = fmt_summary(t.day, t.cycle, t.money, t.quota_earned, t.quota, t.item_count);
            else
                sum = "文件损坏或版本不匹配，无法还原";
            if (!t.deleted_at.empty())
                sum += " · 删除于 " + u8(t.deleted_at);
            dl->AddText(font_bold(), px(14.5f), ImVec2(tx, p0.y + px(12.0f)), t.valid ? kTextPrimary : kDangerText,
                        ellipsize(font_bold(), px(14.5f), title, row_w - px(70.0f) - px(260.0f)).c_str());
            dl->AddText(font_regular(), px(12.0f), ImVec2(tx, p0.y + px(38.0f)),
                        t.valid ? kTextSecondary : kDangerSub,
                        ellipsize(font_regular(), px(12.0f), sum, row_w - px(70.0f) - px(260.0f)).c_str());

            const float btn_h = px(30.0f);
            const float gap = px(8.0f);
            const float bfs = px(12.0f);
            const float bpad = px(12.0f);
            float bx = p1.x - px(12.0f);
            float by = p0.y + (h - btn_h) * 0.5f;
            auto place = [&](const char* id, const char* label, BtnStyle style, bool enabled) -> bool {
                float bw = text_w(font_bold(), bfs, label) + bpad * 2.0f;
                bx -= bw;
                bool clicked = pill_button_at(id, label, ImVec2(bx, by), ImVec2(bw, btn_h), style, enabled);
                bx -= gap;
                return clicked;
            };
            if (place("del", "永久删除", BtnStyle::DangerGhost, base_ready(st)))
            {
                g_ui.perm_file = t.file_name;
                g_ui.perm_is_trash = true;
                open_modal(Modal::ConfirmPermanentDelete);
            }
            if (place("restore", "还原到原栏位", BtnStyle::Secondary, base_ready(st) && t.valid && t.from_slot >= 1))
            {
                g_ui.restore_file = t.file_name;
                g_ui.restore_kind = t.from_kind;
                g_ui.restore_slot = t.from_slot;
                g_ui.restore_name = t.display_name.empty() ? std::wstring(L"未命名存档") : t.display_name;
                g_ui.restore_summary = fmt_summary(t.day, t.cycle, t.money, t.quota_earned, t.quota, t.item_count);
                open_modal(Modal::ConfirmRestoreTrash);
            }
            ImGui::PopID();
        }

        float draw_backup_tab(const game::Status& st, ImVec2 origin, float content_w)
        {
            ImDrawList* dl = ImGui::GetWindowDrawList();
            ImGui::PushID("backup_tab");
            float y = origin.y;

            // Top toolbar
            const float btn_h = px(30.0f);
            const float bfs = px(12.0f);
            const float bpad = px(12.0f);
            int trash_count = static_cast<int>(g_ui.trash.size());
            float bx = origin.x + content_w;
            auto place_tool = [&](const char* id, const char* label, BtnStyle style, bool enabled) -> bool {
                float bw = text_w(font_bold(), bfs, label) + bpad * 2.0f;
                bx -= bw;
                bool clicked = pill_button_at(id, label, ImVec2(bx, y), ImVec2(bw, btn_h), style, enabled);
                bx -= px(8.0f);
                return clicked;
            };
            if (place_tool("openfolder", "打开存档文件夹", BtnStyle::Secondary, true))
            {
                ShellExecuteW(nullptr, L"open", storage::saves_dir().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }
            if (trash_count > 0)
            {
                if (place_tool("cleartrash", "清空回收站", BtnStyle::DangerGhost, base_ready(st)))
                    open_modal(Modal::ConfirmClearTrash);
            }
            dl->AddText(font_regular(), px(11.0f), ImVec2(origin.x + px(2.0f), y + px(8.0f)), kTextTertiary,
                        ellipsize(font_regular(), px(11.0f),
                                  "备份与回收站都保存在 TrashJetSaveKit\\saves 下；删除的存档会先进入回收站，可随时还原。",
                                  content_w - px(360.0f)).c_str());
            y += btn_h + px(12.0f);

            auto section_header = [&](const char* title, int count) {
                dl->AddText(font_bold(), px(12.5f), ImVec2(origin.x + px(2.0f), y), kTextSecondary, title);
                char cb[32];
                snprintf(cb, sizeof(cb), "%d 份", count);
                dl->AddText(font_regular(), px(11.0f), ImVec2(origin.x + px(2.0f) + text_w(font_bold(), px(12.5f), title) + px(10.0f), y + px(1.5f)),
                            kTextTertiary, cb);
                y += px(24.0f);
            };

            // overwrite backups (only overwrite backups + trash are kept on this tab)
            std::vector<const game::BackupItem*> overwrite_list;
            for (const auto& b : g_ui.backups)
            {
                if (b.category == L"overwrite") overwrite_list.push_back(&b);
            }
            section_header("覆盖前旧档备份（最多 20 份 · 覆盖手动档前自动保存）", static_cast<int>(overwrite_list.size()));
            if (overwrite_list.empty())
            {
                dl->AddText(font_regular(), px(12.0f), ImVec2(origin.x + px(14.0f), y + px(4.0f)), kTextTertiary, "暂无覆盖前备份");
                y += px(30.0f);
            }
            else
            {
                for (const game::BackupItem* b : overwrite_list)
                {
                    draw_backup_row_backup(*b, st, ImVec2(origin.x, y), content_w);
                    y += px(68.0f) + px(8.0f);
                }
            }
            y += px(4.0f);

            // trash
            section_header("回收站（最多 20 份 · 删除的存档可在此还原）", trash_count);
            if (g_ui.trash.empty())
            {
                dl->AddText(font_regular(), px(12.0f), ImVec2(origin.x + px(14.0f), y + px(4.0f)), kTextTertiary, "回收站为空");
                y += px(30.0f);
            }
            else
            {
                for (const auto& t : g_ui.trash)
                {
                    draw_backup_row_trash(t, st, ImVec2(origin.x, y), content_w);
                    y += px(68.0f) + px(8.0f);
                }
            }
            ImGui::PopID();
            return y - origin.y + px(4.0f);
        }

        // ---- dialogs ----
        void dialog_title(const char* title, const std::string& subtitle = "")
        {
            ImGui::PushFont(font_bold(), px(20.0f));
            ImGui::TextUnformatted(title);
            ImGui::PopFont();
            if (!subtitle.empty())
            {
                ImGui::PushFont(font_regular(), px(12.0f));
                ImGui::TextColored(vcol(kTextSecondary), "%s", subtitle.c_str());
                ImGui::PopFont();
            }
        }

        float g_dialog_width = 0.0f;
        float dialog_width() { return g_dialog_width; }

        void dialog_note(const char* text, bool danger = false, bool accent = false)
        {
            ImGui::PushFont(font_regular(), px(12.0f));
            ImVec4 col = danger ? vcol(kDangerText)
                                : (accent ? vcol(kAccentBlueText) : vcol(kTextSecondary));
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + dialog_width() * 0.94f);
            ImGui::TextColored(col, "%s", text);
            ImGui::PopTextWrapPos();
            ImGui::PopFont();
        }

        void card_frame(ImVec2 size, ImU32 bg, ImU32 border, float rounding)
        {
            ImVec2 p = ImGui::GetCursorScreenPos();
            ImDrawList* dl = ImGui::GetWindowDrawList();
            dl->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), bg, rounding);
            dl->AddRect(p, ImVec2(p.x + size.x, p.y + size.y), border, rounding, 1.0f);
            ImGui::Dummy(size);
        }

        int name_limit_callback(ImGuiInputTextCallbackData* data)
        {
            if (data->EventFlag == ImGuiInputTextFlags_CallbackAlways)
            {
                int count = 0;
                int cut = -1;
                for (int i = 0; i < data->BufTextLen; ++i)
                {
                    unsigned char c = static_cast<unsigned char>(data->Buf[i]);
                    if ((c & 0xC0) != 0x80)
                    {
                        ++count;
                        if (count == 25)
                        {
                            cut = i;
                            break;
                        }
                    }
                }
                if (cut >= 0 && cut < data->BufTextLen)
                    data->DeleteChars(cut, data->BufTextLen - cut);
            }
            return 0;
        }

        bool name_input(const char* id, float width)
        {
            ImGui::PushFont(font_regular(), px(14.0f));
            ImGui::SetNextItemWidth(width);
            bool changed = ImGui::InputText(id, g_ui.name_buf, sizeof(g_ui.name_buf),
                                            ImGuiInputTextFlags_CallbackAlways, name_limit_callback);
            if (changed)
            {
                std::wstring w = storage::from_utf8(g_ui.name_buf);
                std::wstring lim = limit_chars_w(w, 24);
                if (lim != w)
                {
                    std::string s = u8(lim);
                    strncpy_s(g_ui.name_buf, sizeof(g_ui.name_buf), s.c_str(), _TRUNCATE);
                }
            }
            ImGui::PopFont();
            return changed;
        }

        bool dialog_buttons(const char* cancel_label, const char* ok_label, BtnStyle ok_style, bool ok_enabled, float cw, bool* out_cancel = nullptr)
        {
            ImVec2 start = ImGui::GetCursorScreenPos();
            float h = px(34.0f);
            float ofs = px(13.0f);
            float pad = px(16.0f);
            float ok_w = (ok_label && ok_label[0]) ? (text_w(font_bold(), ofs, ok_label) + pad * 2.0f) : 0.0f;
            float ca_w = (cancel_label && cancel_label[0]) ? (text_w(font_bold(), ofs, cancel_label) + pad * 2.0f) : 0.0f;
            float gap = (ok_w > 0.0f && ca_w > 0.0f) ? px(10.0f) : 0.0f;
            float x = start.x + cw - (ca_w + gap + ok_w);
            bool cancel_clicked = false;
            bool ok_clicked = false;
            ImGui::PushID("dlgbtn");
            if (ca_w > 0.0f)
                cancel_clicked = pill_button_at("cancel", cancel_label, ImVec2(x, start.y), ImVec2(ca_w, h), BtnStyle::Secondary, true);
            if (out_cancel) *out_cancel = cancel_clicked;
            if (ok_w > 0.0f)
                ok_clicked = pill_button_at("ok", ok_label, ImVec2(x + ca_w + gap, start.y), ImVec2(ok_w, h), ok_style, ok_enabled);
            ImGui::PopID();
            ImGui::SetCursorScreenPos(ImVec2(start.x, start.y + h));
            ImGui::Dummy(ImVec2(cw, px(1.0f)));
            return ok_clicked;
        }

        bool begin_dialog(const char* popup_id, float cw)
        {
            g_dialog_width = cw;
            ImGui::SetNextWindowSizeConstraints(ImVec2(cw + px(44.0f), 0.0f), ImVec2(cw + px(44.0f), FLT_MAX));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(px(22.0f), px(20.0f)));
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(px(9.0f), px(9.0f)));
            ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
            ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0, 0, 0, 0));
            bool open = ImGui::BeginPopupModal(popup_id, nullptr,
                                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                                               ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove |
                                               ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            if (open)
            {
                ImGui::Dummy(ImVec2(cw, px(0.5f)));
                ImVec2 wp = ImGui::GetWindowPos();
                ImVec2 ws = ImGui::GetWindowSize();
                ImDrawList* pdl = ImGui::GetWindowDrawList();
                // The popup window itself has a transparent square background; paint a
                // rounded card here so no square corners / rectangular backing show through.
                pdl->AddRectFilled(wp, ImVec2(wp.x + ws.x, wp.y + ws.y), kDialogBg, px(20.0f));
                pdl->AddRect(ImVec2(wp.x + px(0.8f), wp.y + px(0.8f)),
                             ImVec2(wp.x + ws.x - px(0.8f), wp.y + ws.y - px(0.8f)),
                             kDialogBorder, px(20.0f), px(1.3f));
                pdl->AddLine(ImVec2(wp.x + px(22.0f), wp.y + px(1.5f)),
                             ImVec2(wp.x + ws.x - px(22.0f), wp.y + px(1.5f)),
                             kDialogHighlight, px(1.0f));
            }
            return open;
        }

        void end_dialog()
        {
            ImGui::EndPopup();
            ImGui::PopStyleColor();
            ImGui::PopStyleVar(3);
        }

        void draw_modals(const game::Status& st)
        {
            double now = ImGui::GetTime();
            bool can_use = can_use_now(st);
            bool ready = base_ready(st);

            // 1) Save manual dialog
            if (g_ui.modal == Modal::SaveManual)
            {
                float cw = px(430.0f);
                if (begin_dialog(kPopupSave, cw))
                {
                    g_ui.modal_opened = true;
                    char sub[128];
                    bool occupied = g_ui.save_slot >= 1 && g_ui.save_slot <= 8 && g_ui.manual[g_ui.save_slot].exists;
                    snprintf(sub, sizeof(sub), "手动档 %d · 输入备注名（最多 24 个字符）", g_ui.save_slot);
                    dialog_title("保存当前进度", sub);
                    ImGui::PushFont(font_regular(), px(12.0f));
                    ImGui::TextColored(vcol(kTextSecondary), "备注名");
                    ImGui::PopFont();
                    name_input("##save_name", cw);

                    if (occupied)
                    {
                        const game::SlotMeta& old = g_ui.manual[g_ui.save_slot];
                        std::string oname = u8(old.display_name);
                        std::string sum = fmt_summary(old.day, old.cycle, old.money, old.quota_earned, old.quota, old.item_count);
                        ImVec2 cp = ImGui::GetCursorScreenPos();
                        float ch = px(78.0f);
                        card_frame(ImVec2(cw, ch), kWarnBg, kWarnBorder, px(12.0f));
                        ImDrawList* dl = ImGui::GetWindowDrawList();
                        dl->AddText(font_bold(), px(12.5f), ImVec2(cp.x + px(12.0f), cp.y + px(10.0f)), kWarnText,
                                    ellipsize(font_bold(), px(12.5f), "此栏位已有存档「" + oname + "」", cw - px(24.0f)).c_str());
                        dl->AddText(font_regular(), px(11.5f), ImVec2(cp.x + px(12.0f), cp.y + px(31.0f)), kWarnSub,
                                    ellipsize(font_regular(), px(11.5f), sum, cw - px(24.0f)).c_str());
                        dl->AddText(font_regular(), px(11.5f), ImVec2(cp.x + px(12.0f), cp.y + px(49.0f)), kTextTertiary,
                                    "保存后将覆盖旧档；旧档会自动备份到「备份」页，可找回。");
                    }
                    else
                    {
                        ImVec2 cp = ImGui::GetCursorScreenPos();
                        float ch = px(48.0f);
                        card_frame(ImVec2(cw, ch), kCardBg, kCardBorder, px(12.0f));
                        ImDrawList* dl = ImGui::GetWindowDrawList();
                        dl->AddText(font_regular(), px(12.0f), ImVec2(cp.x + px(12.0f), cp.y + px(13.0f)), kTextSecondary,
                                    "将保存到空栏位；保存后可在列表中立即读取。");
                    }
                    if (!can_use)
                    {
                        std::wstring rw = st.reason.empty() ? std::wstring(st.busy || g_ui.action_pending ? L"正在处理中…" : L"当前状态不可保存") : st.reason;
                        std::string r = u8(rw);
                        dialog_note(("当前不可保存：" + r).c_str(), true);
                    }
                    bool cancel_c = false;
                    bool ok_c = dialog_buttons("取消", occupied ? "覆盖保存" : "保存", occupied ? BtnStyle::Danger : BtnStyle::Primary, can_use, cw, &cancel_c);
                    if (cancel_c || ok_c)
                    {
                        if (ok_c)
                        {
                            std::wstring nm = current_name_trimmed();
                            if (nm.empty()) nm = game::default_slot_name(L"manual", g_ui.save_slot);
                            game::Action a;
                            a.type = game::ActionType::SaveManual;
                            a.kind = L"manual";
                            a.slot = g_ui.save_slot;
                            a.display_name = nm;
                            submit_ui_action(a, now);
                        }
                        ImGui::CloseCurrentPopup();
                        close_modal();
                    }
                    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
                    {
                        ImGui::CloseCurrentPopup();
                        close_modal();
                    }
                }
                end_dialog();
            }

            // 2) Confirm load / restore backup
            if (g_ui.modal == Modal::ConfirmLoad)
            {
                float cw = px(470.0f);
                if (begin_dialog(kPopupLoad, cw))
                {
                    g_ui.modal_opened = true;
                    bool is_backup = g_ui.load_is_backup;
                    const game::SlotMeta* tm = nullptr;
                    const game::BackupItem* bi = nullptr;
                    if (is_backup)
                    {
                        for (const auto& b : g_ui.backups)
                        {
                            if (b.file_name == g_ui.load_backup_file) { bi = &b; break; }
                        }
                    }
                    else if (g_ui.load_kind == L"auto" && g_ui.load_slot >= 1 && g_ui.load_slot <= 8)
                        tm = &g_ui.autos[g_ui.load_slot];
                    else if (g_ui.load_kind == L"manual" && g_ui.load_slot >= 1 && g_ui.load_slot <= 8)
                        tm = &g_ui.manual[g_ui.load_slot];

                    std::string target_name;
                    std::string target_sum;
                    std::string target_time;
                    bool target_valid = false;
                    if (is_backup && bi)
                    {
                        target_valid = bi->valid;
                        target_name = "覆盖前旧档备份 · " + std::string(bi->original_kind == L"auto" ? "自动档" : "手动档") + " " + std::to_string(bi->original_slot);
                        if (!bi->saved_at.empty()) target_time = u8(bi->saved_at);
                        if (target_valid)
                            target_sum = fmt_summary(bi->day, bi->cycle, bi->money, bi->quota_earned, bi->quota, bi->item_count);
                        else
                            target_sum = "文件损坏或版本不匹配";
                    }
                    else if (tm)
                    {
                        target_valid = tm->exists && tm->valid;
                        target_name = std::string(g_ui.load_kind == L"auto" ? "自动档 " : "手动档 ") + std::to_string(g_ui.load_slot) +
                                      "「" + u8(tm->display_name) + "」";
                        if (target_valid)
                            target_sum = fmt_summary(tm->day, tm->cycle, tm->money, tm->quota_earned, tm->quota, tm->item_count);
                        else
                            target_sum = "文件不存在或已损坏";
                        target_time = u8(tm->saved_at);
                    }
                    dialog_title(is_backup ? "从备份恢复" : "读取存档", target_name);

                    // current card
                    {
                        ImVec2 cp = ImGui::GetCursorScreenPos();
                        float ch = px(74.0f);
                        card_frame(ImVec2(cw, ch), kCardBg, kCardBorder, px(13.0f));
                        ImDrawList* dl = ImGui::GetWindowDrawList();
                        dl->AddText(font_bold(), px(11.0f), ImVec2(cp.x + px(14.0f), cp.y + px(9.0f)), kTextTertiary, "当前进度");
                        std::string src = st.found ? (st.source_desc.empty() ? "新开局（尚未保存 / 读取）" : "来自：" + u8(st.source_desc))
                                                   : "未检测到游戏世界";
                        dl->AddText(font_bold(), px(13.0f), ImVec2(cp.x + px(14.0f), cp.y + px(26.0f)), kTextPrimary,
                                    ellipsize(font_bold(), px(13.0f), src, cw - px(28.0f)).c_str());
                        if (st.found)
                        {
                            std::string cs = fmt_summary(st.day, st.cycle, st.money, st.quota_earned, st.quota, 0);
                            // remove item count for live status
                            auto pos = cs.rfind(" · 物品");
                            if (pos != std::string::npos) cs = cs.substr(0, pos);
                            dl->AddText(font_regular(), px(11.5f), ImVec2(cp.x + px(14.0f), cp.y + px(48.0f)), kTextSecondary,
                                        ellipsize(font_regular(), px(11.5f), cs, cw - px(28.0f)).c_str());
                        }
                    }
                    {
                        ImGui::PushFont(font_bold(), px(11.5f));
                        ImGui::TextColored(vcol(kAccentBlueText), "%s", is_backup ? "↑ 恢复为此备份状态" : "↓ 读取后");
                        ImGui::PopFont();
                    }
                    // target card
                    {
                        ImVec2 cp = ImGui::GetCursorScreenPos();
                        float ch = px(86.0f);
                        card_frame(ImVec2(cw, ch), kBlueTintBg, kBlueTintBorder, px(13.0f));
                        ImDrawList* dl = ImGui::GetWindowDrawList();
                        dl->AddText(font_bold(), px(11.0f), ImVec2(cp.x + px(14.0f), cp.y + px(9.0f)), kBlueTitle, "目标存档");
                        dl->AddText(font_bold(), px(14.0f), ImVec2(cp.x + px(14.0f), cp.y + px(26.0f)), kTextPrimary,
                                    ellipsize(font_bold(), px(14.0f), target_name, cw - px(28.0f)).c_str());
                        dl->AddText(font_regular(), px(12.0f), ImVec2(cp.x + px(14.0f), cp.y + px(48.0f)),
                                    target_valid ? kTextSecondary : kDangerSub,
                                    ellipsize(font_regular(), px(12.0f), target_sum, cw - px(28.0f)).c_str());
                        if (target_valid && !target_time.empty())
                            dl->AddText(font_regular(), px(11.0f), ImVec2(cp.x + px(14.0f), cp.y + px(66.0f)), kTextTertiary,
                                        ellipsize(font_regular(), px(11.0f), "保存于 " + target_time, cw - px(28.0f)).c_str());
                    }
                    {
                        ImGui::PushFont(font_regular(), px(11.5f));
                        ImGui::TextColored(vcol(kTextSecondary), "%s",
                                           "· 读取会直接覆盖当前进度，不会自动备份；可先手动保存到空栏位。");
                        if (st.found && st.player_count > 1)
                        {
                            char lb[160];
                            snprintf(lb, sizeof(lb), "· 联机中（%d 人）：房主读取后，房间内其他玩家会同步刷新为新进度。", st.player_count);
                            ImGui::TextColored(vcol(kAccentBlueText), "%s", lb);
                        }
                        else
                        {
                            ImGui::TextColored(vcol(kTextSecondary), "%s", "· 读取后 5 秒内不会触发自动存档。");
                        }
                        ImGui::PopFont();
                    }
                    if (!can_use)
                    {
                        std::wstring rw = st.reason.empty() ? std::wstring(st.busy || g_ui.action_pending ? L"正在处理中…" : L"当前状态不可读取") : st.reason;
                        std::string r = u8(rw);
                        dialog_note(("当前不可读取：" + r).c_str(), true);
                    }
                    bool cancel_c = false;
                    bool ok_c = dialog_buttons("取消", is_backup ? "恢复备份" : "读取", BtnStyle::Primary, can_use && target_valid, cw, &cancel_c);
                    if (ok_c)
                    {
                        game::Action a;
                        if (is_backup)
                        {
                            a.type = game::ActionType::LoadBackup;
                            a.file = g_ui.load_backup_file;
                        }
                        else
                        {
                            a.type = game::ActionType::Load;
                            a.kind = g_ui.load_kind;
                            a.slot = g_ui.load_slot;
                        }
                        submit_ui_action(a, now);
                        ImGui::CloseCurrentPopup();
                        close_modal();
                    }
                    else if (cancel_c || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
                    {
                        ImGui::CloseCurrentPopup();
                        close_modal();
                    }
                }
                end_dialog();
            }

            // 3) Rename
            if (g_ui.modal == Modal::RenameSlot)
            {
                float cw = px(420.0f);
                if (begin_dialog(kPopupRename, cw))
                {
                    g_ui.modal_opened = true;
                    char sub[96];
                    snprintf(sub, sizeof(sub), "手动档 %d · 只改备注名，不改动进度内容和保存时间", g_ui.rename_slot);
                    dialog_title("重命名", sub);
                    name_input("##rename_name", cw);
                    bool cancel_c = false;
                    bool ok_c = dialog_buttons("取消", "确定", BtnStyle::Primary, ready, cw, &cancel_c);
                    if (ok_c)
                    {
                        game::Action a;
                        a.type = game::ActionType::RenameSlot;
                        a.kind = L"manual";
                        a.slot = g_ui.rename_slot;
                        a.display_name = current_name_trimmed();
                        submit_ui_action(a, now);
                        ImGui::CloseCurrentPopup();
                        close_modal();
                    }
                    else if (cancel_c || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
                    {
                        ImGui::CloseCurrentPopup();
                        close_modal();
                    }
                }
                end_dialog();
            }

            // 5) Confirm delete slot
            if (g_ui.modal == Modal::ConfirmDelete)
            {
                float cw = px(430.0f);
                if (begin_dialog(kPopupDelete, cw))
                {
                    g_ui.modal_opened = true;
                    const game::SlotMeta& m = g_ui.del_kind == L"auto" ? g_ui.autos[g_ui.del_slot] : g_ui.manual[g_ui.del_slot];
                    std::string sub = std::string(g_ui.del_kind == L"auto" ? "自动档 " : "手动档 ") + std::to_string(g_ui.del_slot) +
                                      "「" + u8(m.display_name) + "」";
                    dialog_title("删除存档", sub);
                    {
                        ImVec2 cp = ImGui::GetCursorScreenPos();
                        float ch = px(56.0f);
                        card_frame(ImVec2(cw, ch), kCardBg, kCardBorder, px(12.0f));
                        ImDrawList* dl = ImGui::GetWindowDrawList();
                        std::string s = m.valid ? fmt_summary(m.day, m.cycle, m.money, m.quota_earned, m.quota, m.item_count)
                                                : "损坏的存档文件";
                        dl->AddText(font_regular(), px(12.0f), ImVec2(cp.x + px(12.0f), cp.y + px(10.0f)), kTextSecondary,
                                    ellipsize(font_regular(), px(12.0f), s, cw - px(24.0f)).c_str());
                        dl->AddText(font_regular(), px(11.0f), ImVec2(cp.x + px(12.0f), cp.y + px(32.0f)), kTextTertiary,
                                    ellipsize(font_regular(), px(11.0f), "保存于 " + u8(m.saved_at), cw - px(24.0f)).c_str());
                    }
                    dialog_note("删除后移入回收站，可在「备份」页签还原或永久删除。", false, true);
                    bool cancel_c = false;
                    bool ok_c = dialog_buttons("取消", "移入回收站", BtnStyle::Danger, ready, cw, &cancel_c);
                    if (ok_c)
                    {
                        game::Action a;
                        a.type = game::ActionType::DeleteSlot;
                        a.kind = g_ui.del_kind;
                        a.slot = g_ui.del_slot;
                        submit_ui_action(a, now);
                        ImGui::CloseCurrentPopup();
                        close_modal();
                    }
                    else if (cancel_c || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
                    {
                        ImGui::CloseCurrentPopup();
                        close_modal();
                    }
                }
                end_dialog();
            }

            // 6) Confirm restore trash
            if (g_ui.modal == Modal::ConfirmRestoreTrash)
            {
                float cw = px(450.0f);
                if (begin_dialog(kPopupRestore, cw))
                {
                    g_ui.modal_opened = true;
                    std::wstring ok = g_ui.restore_kind == L"auto" ? L"自动档" : L"手动档";
                    std::string sub = u8(ok) + " " + std::to_string(g_ui.restore_slot) + "「" + u8(g_ui.restore_name) + "」";
                    dialog_title("还原存档", sub);
                    {
                        ImVec2 cp = ImGui::GetCursorScreenPos();
                        float ch = px(48.0f);
                        card_frame(ImVec2(cw, ch), kCardBg, kCardBorder, px(12.0f));
                        ImDrawList* dl = ImGui::GetWindowDrawList();
                        dl->AddText(font_regular(), px(12.0f), ImVec2(cp.x + px(12.0f), cp.y + px(14.0f)), kTextSecondary,
                                    ellipsize(font_regular(), px(12.0f), g_ui.restore_summary, cw - px(24.0f)).c_str());
                    }
                    const game::SlotMeta& cur = g_ui.restore_kind == L"auto" ? g_ui.autos[g_ui.restore_slot] : g_ui.manual[g_ui.restore_slot];
                    if (cur.exists)
                    {
                        std::string oname = u8(cur.display_name);
                        ImVec2 cp = ImGui::GetCursorScreenPos();
                        float ch = px(54.0f);
                        card_frame(ImVec2(cw, ch), kWarnBg, kWarnBorder, px(12.0f));
                        ImDrawList* dl = ImGui::GetWindowDrawList();
                        dl->AddText(font_bold(), px(12.0f), ImVec2(cp.x + px(12.0f), cp.y + px(9.0f)), kWarnText,
                                    ellipsize(font_bold(), px(12.0f), "原栏位已有「" + oname + "」", cw - px(24.0f)).c_str());
                        dl->AddText(font_regular(), px(11.0f), ImVec2(cp.x + px(12.0f), cp.y + px(29.0f)), kWarnSub,
                                    "还原会覆盖它；覆盖前会自动备份旧档到「备份」页。");
                    }
                    bool cancel_c = false;
                    bool ok_c = dialog_buttons("取消", cur.exists ? "备份并还原" : "还原", BtnStyle::Primary, ready, cw, &cancel_c);
                    if (ok_c)
                    {
                        game::Action a;
                        a.type = game::ActionType::RestoreTrash;
                        a.file = g_ui.restore_file;
                        submit_ui_action(a, now);
                        ImGui::CloseCurrentPopup();
                        close_modal();
                    }
                    else if (cancel_c || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
                    {
                        ImGui::CloseCurrentPopup();
                        close_modal();
                    }
                }
                end_dialog();
            }

            // 7) Confirm permanent delete
            if (g_ui.modal == Modal::ConfirmPermanentDelete)
            {
                float cw = px(410.0f);
                if (begin_dialog(kPopupPerm, cw))
                {
                    g_ui.modal_opened = true;
                    dialog_title("永久删除", g_ui.perm_is_trash ? "从回收站永久删除" : "删除备份文件");
                    dialog_note(g_ui.perm_is_trash ? "确定永久删除这份回收站存档吗？此操作不可恢复。"
                                                   : "确定永久删除这份备份吗？此操作不可恢复。", false);
                    {
                        ImGui::PushFont(font_regular(), px(11.0f));
                        ImGui::TextColored(vcol(kTextTertiary), "%s", u8(g_ui.perm_file).c_str());
                        ImGui::PopFont();
                    }
                    bool cancel_c = false;
                    bool ok_c = dialog_buttons("取消", "永久删除", BtnStyle::Danger, ready, cw, &cancel_c);
                    if (ok_c)
                    {
                        game::Action a;
                        a.type = g_ui.perm_is_trash ? game::ActionType::DeleteTrashFile : game::ActionType::DeleteBackupFile;
                        a.file = g_ui.perm_file;
                        submit_ui_action(a, now);
                        ImGui::CloseCurrentPopup();
                        close_modal();
                    }
                    else if (cancel_c || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
                    {
                        ImGui::CloseCurrentPopup();
                        close_modal();
                    }
                }
                end_dialog();
            }

            // 8) Clear trash
            if (g_ui.modal == Modal::ConfirmClearTrash)
            {
                float cw = px(410.0f);
                if (begin_dialog(kPopupClear, cw))
                {
                    g_ui.modal_opened = true;
                    dialog_title("清空回收站");
                    char buf[160];
                    snprintf(buf, sizeof(buf), "将永久删除回收站中的 %d 份存档，此操作不可恢复。", static_cast<int>(g_ui.trash.size()));
                    dialog_note(buf, false);
                    bool cancel_c = false;
                    bool ok_c = dialog_buttons("取消", "清空回收站", BtnStyle::Danger, ready, cw, &cancel_c);
                    if (ok_c)
                    {
                        game::Action a;
                        a.type = game::ActionType::ClearTrash;
                        submit_ui_action(a, now);
                        ImGui::CloseCurrentPopup();
                        close_modal();
                    }
                    else if (cancel_c || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
                    {
                        ImGui::CloseCurrentPopup();
                        close_modal();
                    }
                }
                end_dialog();
            }

            // 9) Settings
            if (g_ui.modal == Modal::Settings)
            {
                float cw = px(480.0f);
                if (begin_dialog(kPopupSettings, cw))
                {
                    g_ui.modal_opened = true;
                    dialog_title("设置", "保存在 TrashJetSaveKit\\settings.json，随绿色包一起迁移");

                    // Appearance: light (white) / dark (black), system-style segmented cards
                    ImGui::PushFont(font_regular(), px(12.0f));
                    ImGui::TextColored(vcol(kTextSecondary), "界面外观");
                    ImGui::PopFont();
                    ImVec2 opt_pos = ImGui::GetCursorScreenPos();
                    const float ogap = px(12.0f);
                    const float ow = (cw - ogap) * 0.5f;
                    const float oh = px(76.0f);
                    ImDrawList* dl = ImGui::GetWindowDrawList();
                    auto theme_card = [&](const char* id, ImVec2 pos, const char* title, const char* sub,
                                          bool dark_opt, bool selected) -> bool {
                        ImGui::PushID(id);
                        ImGui::SetCursorScreenPos(pos);
                        bool clicked = ImGui::InvisibleButton("##theme", ImVec2(ow, oh));
                        bool hov = ImGui::IsItemHovered();
                        ImGui::PopID();
                        ImU32 card_bg = selected ? (g_dark_theme ? rgba(10, 132, 255, 44) : rgba(0, 122, 255, 22))
                                                 : (hov ? ink(16) : ink(9));
                        ImU32 card_bd = selected ? kAccentBlue : ink(hov ? 52 : 30);
                        dl->AddRectFilled(pos, ImVec2(pos.x + ow, pos.y + oh), card_bg, px(14.0f));
                        dl->AddRect(pos, ImVec2(pos.x + ow, pos.y + oh), card_bd, px(14.0f), px(selected ? 2.0f : 1.2f));
                        ImVec2 sc(pos.x + px(32.0f), pos.y + oh * 0.5f);
                        float sr = px(16.0f);
                        if (dark_opt)
                        {
                            dl->AddCircleFilled(sc, sr, rgba(28, 31, 40, 255), 32);
                            dl->AddCircle(sc, sr, rgba(255, 255, 255, 130), 32, px(1.2f));
                        }
                        else
                        {
                            dl->AddCircleFilled(sc, sr, rgba(255, 255, 255, 255), 32);
                            dl->AddCircle(sc, sr, rgba(0, 0, 0, 78), 32, px(1.2f));
                        }
                        dl->AddText(font_bold(), px(14.0f), ImVec2(pos.x + px(58.0f), pos.y + px(14.0f)), kTextPrimary, title);
                        dl->AddText(font_regular(), px(10.5f), ImVec2(pos.x + px(58.0f), pos.y + px(40.0f)), kTextTertiary, sub);
                        if (selected)
                        {
                            ImVec2 ck(pos.x + ow - px(20.0f), pos.y + px(20.0f));
                            dl->AddCircleFilled(ck, px(9.0f), kAccentBlue, 20);
                            dl->AddLine(ImVec2(ck.x - px(4.0f), ck.y), ImVec2(ck.x - px(1.0f), ck.y + px(3.5f)),
                                        rgba(255, 255, 255, 255), px(1.8f));
                            dl->AddLine(ImVec2(ck.x - px(1.0f), ck.y + px(3.5f)), ImVec2(ck.x + px(4.5f), ck.y - px(3.5f)),
                                        rgba(255, 255, 255, 255), px(1.8f));
                        }
                        return clicked;
                    };
                    bool clicked_light = theme_card("theme_light", opt_pos, "浅色", "白色磨砂玻璃（默认）", false, !st.dark_theme);
                    bool clicked_dark = theme_card("theme_dark", ImVec2(opt_pos.x + ow + ogap, opt_pos.y),
                                                  "深色", "黑色磨砂玻璃", true, st.dark_theme);
                    ImGui::SetCursorScreenPos(ImVec2(opt_pos.x, opt_pos.y + oh + px(14.0f)));
                    if (clicked_light && st.dark_theme)
                        game::set_dark_theme(false);
                    if (clicked_dark && !st.dark_theme)
                        game::set_dark_theme(true);

                    ImVec2 cp = ImGui::GetCursorScreenPos();
                    float ch = px(94.0f);
                    bool on = st.auto_load_latest;
                    card_frame(ImVec2(cw, ch), kCardBg, kCardBorder, px(13.0f));
                    dl->AddText(font_bold(), px(13.5f), ImVec2(cp.x + px(14.0f), cp.y + px(12.0f)), kTextPrimary, "进入大厅时自动读取最近存档");
                    dl->AddText(font_regular(), px(11.0f), ImVec2(cp.x + px(14.0f), cp.y + px(38.0f)), kTextTertiary,
                                ellipsize(font_regular(), px(11.0f), "默认关闭。开启后仅房主生效：进入全新大厅约 1.5 秒后自动读取", cw - px(96.0f)).c_str());
                    dl->AddText(font_regular(), px(11.0f), ImVec2(cp.x + px(14.0f), cp.y + px(56.0f)), kTextTertiary,
                                ellipsize(font_regular(), px(11.0f), "最近保存的有效存档（读取会直接覆盖当前进度，不会自动备份）。", cw - px(96.0f)).c_str());
                    // toggle switch
                    float sw_w = px(46.0f), sw_h = px(27.0f);
                    ImVec2 sw_pos(cp.x + cw - sw_w - px(14.0f), cp.y + px(16.0f));
                    ImGui::PushID("autoload_sw");
                    ImGui::SetCursorScreenPos(sw_pos);
                    bool clicked = ImGui::InvisibleButton("##sw", ImVec2(sw_w, sw_h));
                    bool hov = ImGui::IsItemHovered();
                    ImGui::PopID();
                    ImU32 track = on ? (g_dark_theme ? rgba(48, 209, 88, hov ? 255 : 235) : rgba(36, 138, 61, hov ? 255 : 240))
                                     : ink(hov ? 72 : 48);
                    dl->AddRectFilled(sw_pos, ImVec2(sw_pos.x + sw_w, sw_pos.y + sw_h), track, sw_h * 0.5f);
                    float knob_r = sw_h * 0.5f - px(2.5f);
                    float knob_x = on ? (sw_pos.x + sw_w - sw_h * 0.5f) : (sw_pos.x + sw_h * 0.5f);
                    dl->AddCircleFilled(ImVec2(knob_x, sw_pos.y + sw_h * 0.5f), knob_r, rgba(255, 255, 255, 250), 20);
                    ImGui::SetCursorScreenPos(ImVec2(cp.x, cp.y + ch + px(2.0f)));
                    ImGui::Dummy(ImVec2(cw, px(1.0f)));
                    if (clicked)
                        game::set_auto_load_latest(!on);

                    // 无限复活（救援绳无限）
                    ImVec2 rp = ImGui::GetCursorScreenPos();
                    rp.y += px(6.0f);
                    const float rh = px(94.0f);
                    bool rev_on = st.infinite_revive;
                    ImGui::SetCursorScreenPos(rp);
                    card_frame(ImVec2(cw, rh), kCardBg, kCardBorder, px(13.0f));
                    dl->AddText(font_bold(), px(13.5f), ImVec2(rp.x + px(14.0f), rp.y + px(12.0f)), kTextPrimary, "无限复活");
                    dl->AddText(font_regular(), px(11.0f), ImVec2(rp.x + px(14.0f), rp.y + px(38.0f)), kTextTertiary,
                                ellipsize(font_regular(), px(11.0f), "开启后始终保留 3 条救援绳，掉下飞机可无限次复活。", cw - px(96.0f)).c_str());
                    dl->AddText(font_regular(), px(11.0f), ImVec2(rp.x + px(14.0f), rp.y + px(56.0f)), kTextTertiary,
                                ellipsize(font_regular(), px(11.0f), "联机时由房主开启才生效；关闭后按剩余次数正常消耗。", cw - px(96.0f)).c_str());
                    {
                        float rsw_w = px(46.0f), rsw_h = px(27.0f);
                        ImVec2 rsw_pos(rp.x + cw - rsw_w - px(14.0f), rp.y + px(16.0f));
                        ImGui::PushID("inf_revive_sw");
                        ImGui::SetCursorScreenPos(rsw_pos);
                        bool rclicked = ImGui::InvisibleButton("##sw", ImVec2(rsw_w, rsw_h));
                        bool rhov = ImGui::IsItemHovered();
                        ImGui::PopID();
                        ImU32 rtrack = rev_on ? (g_dark_theme ? rgba(48, 209, 88, rhov ? 255 : 235) : rgba(36, 138, 61, rhov ? 255 : 240))
                                              : ink(rhov ? 72 : 48);
                        dl->AddRectFilled(rsw_pos, ImVec2(rsw_pos.x + rsw_w, rsw_pos.y + rsw_h), rtrack, rsw_h * 0.5f);
                        float rknob_r = rsw_h * 0.5f - px(2.5f);
                        float rknob_x = rev_on ? (rsw_pos.x + rsw_w - rsw_h * 0.5f) : (rsw_pos.x + rsw_h * 0.5f);
                        dl->AddCircleFilled(ImVec2(rknob_x, rsw_pos.y + rsw_h * 0.5f), rknob_r, rgba(255, 255, 255, 250), 20);
                        if (rclicked)
                            game::set_infinite_revive(!rev_on);
                    }
                    ImGui::SetCursorScreenPos(ImVec2(rp.x, rp.y + rh + px(2.0f)));
                    ImGui::Dummy(ImVec2(cw, px(1.0f)));

                    bool cancel_c = false;
                    bool close_c = dialog_buttons(nullptr, "关闭", BtnStyle::Primary, true, cw);
                    if (close_c || cancel_c || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
                    {
                        ImGui::CloseCurrentPopup();
                        close_modal();
                    }
                }
                end_dialog();
            }

            // If the popup was closed by ImGui itself (e.g. Escape), reset state.
            if (g_ui.modal != Modal::None && g_ui.modal_opened && !ImGui::IsPopupOpen(popup_id_for(g_ui.modal)))
            {
                g_ui.modal = Modal::None;
                g_ui.modal_opened = false;
            }
        }

        // ---- main panel ----
        void draw_ui(const game::Status& st)
        {
            double now = ImGui::GetTime();
            ImGuiIO& io = ImGui::GetIO();
            ImVec2 disp = io.DisplaySize;
            float win_w = std::min(px(980.0f), disp.x - px(32.0f));
            float win_h = std::min(px(680.0f), disp.y - px(32.0f));
            if (win_w < px(560.0f)) win_w = px(560.0f);
            if (win_h < px(460.0f)) win_h = px(460.0f);
            float anim_t = static_cast<float>((now - g_ui.open_time) / 0.16);
            if (anim_t < 0.0f) anim_t = 0.0f;
            if (anim_t > 1.0f) anim_t = 1.0f;
            float ease = 1.0f - (1.0f - anim_t) * (1.0f - anim_t) * (1.0f - anim_t);
            float slide = (1.0f - ease) * px(12.0f);
            ImVec2 wp((disp.x - win_w) * 0.5f, (disp.y - win_h) * 0.5f + slide);

            // Dim the game behind the panel.
            ImDrawList* bg = ImGui::GetBackgroundDrawList();
            bg->AddRectFilled(ImVec2(0, 0), disp, IM_COL32(0, 0, 0, static_cast<int>(112 * ease)));

            ImGui::SetNextWindowPos(wp, ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2(win_w, win_h), ImGuiCond_Always);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
            ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));
            ImGui::Begin("##savekit_main", nullptr,
                         ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                             ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNav);

            ImDrawList* dl = ImGui::GetWindowDrawList();
            ImVec2 p0 = wp;
            ImVec2 p1(wp.x + win_w, wp.y + win_h);
            draw_glass_window(dl, p0, p1, px(26.0f));

            const float padx = px(28.0f);
            float content_left = p0.x + padx;
            float content_w = win_w - padx * 2.0f;

            // ---- Header ----
            float hy = p0.y + px(20.0f);
            dl->AddText(font_bold(), px(26.0f), ImVec2(content_left, hy), kTextPrimary, "存档管理");
            dl->AddText(font_regular(), px(11.5f), ImVec2(content_left + px(2.0f), hy + px(34.0f)), kTextTertiary,
                        "ALL PASSENGERS BUCKLE UP Demo · 本地存档工具");

            // Header buttons: [continue] [settings] [x]
            {
                const float bh = px(34.0f);
                const float bfs = px(12.5f);
                const float bpad = px(14.0f);
                float bx_right = p1.x - padx;
                float by = p0.y + px(20.0f);
                ImGui::PushID("hdr");
                const char* close_lbl = "×";
                float close_w = px(34.0f);
                bx_right -= close_w;
                if (pill_button_at("close", close_lbl, ImVec2(bx_right, by), ImVec2(close_w, bh), BtnStyle::Ghost, true))
                    g_ui_open.store(false);
                bx_right -= px(8.0f);
                const char* set_lbl = "设置";
                float set_w = text_w(font_bold(), bfs, set_lbl) + bpad * 2.0f;
                bx_right -= set_w;
                if (pill_button_at("settings", set_lbl, ImVec2(bx_right, by), ImVec2(set_w, bh), BtnStyle::Secondary, true))
                    open_modal(Modal::Settings);
                bx_right -= px(8.0f);
                // Continue: newest valid slot among manual / auto
                std::wstring latest_kind;
                int latest_slot = 0;
                int64_t latest_t = -1;
                for (int i = 1; i <= 8; ++i)
                {
                    if (g_ui.manual[i].exists && g_ui.manual[i].valid && g_ui.manual[i].saved_unix > latest_t)
                    {
                        latest_t = g_ui.manual[i].saved_unix;
                        latest_kind = L"manual";
                        latest_slot = i;
                    }
                    if (g_ui.autos[i].exists && g_ui.autos[i].valid && g_ui.autos[i].saved_unix > latest_t)
                    {
                        latest_t = g_ui.autos[i].saved_unix;
                        latest_kind = L"auto";
                        latest_slot = i;
                    }
                }
                const char* cont_lbl = "继续游戏";
                float cont_w = text_w(font_bold(), bfs, cont_lbl) + bpad * 2.0f + px(4.0f);
                bx_right -= cont_w;
                if (pill_button_at("continue", cont_lbl, ImVec2(bx_right, by), ImVec2(cont_w, bh), BtnStyle::Primary,
                                   can_use_now(st) && latest_slot > 0))
                {
                    g_ui.load_kind = latest_kind;
                    g_ui.load_slot = latest_slot;
                    g_ui.load_is_backup = false;
                    open_modal(Modal::ConfirmLoad);
                }
                ImGui::PopID();
            }

            // ---- Status pill + summary + source ----
            float sy = p0.y + px(76.0f);
            ImU32 st_col = kAccentGreen;
            std::string st_text;
            if (!st.api_ok)
            {
                st_col = kAccentRed;
                st_text = "存档组件未就绪（请查看 savekit.log）";
            }
            else if (!st.found)
            {
                st_col = kAccentOrange;
                st_text = "等待进入游戏大厅";
            }
            else if (!st.in_lobby)
            {
                st_col = kAccentOrange;
                st_text = "飞行中 / 非大厅 · 不可存读档";
            }
            else if (!st.is_host)
            {
                st_col = kAccentOrange;
                st_text = "联机中 · 非房主 · 仅房主可存读档";
            }
            else if (st.gate_open)
            {
                st_col = kAccentOrange;
                st_text = "登机口已打开 · 不可存读档";
            }
            else
            {
                st_text = "航站楼大厅 · 可存读档 · 房主";
            }
            {
                float fs = px(12.0f);
                float tw = text_w(font_bold(), fs, st_text.c_str());
                float pw = tw + px(34.0f);
                float ph = px(26.0f);
                ImVec2 sp(content_left, sy);
                dl->AddRectFilled(sp, ImVec2(sp.x + pw, sp.y + ph), fade_col(st_col, 0.16f), ph * 0.5f);
                dl->AddRect(sp, ImVec2(sp.x + pw, sp.y + ph), fade_col(st_col, 0.42f), ph * 0.5f, 1.0f);
                dl->AddCircleFilled(ImVec2(sp.x + px(14.0f), sp.y + ph * 0.5f), px(3.5f), st_col, 12);
                dl->AddText(font_bold(), fs, ImVec2(sp.x + px(24.0f), sp.y + (ph - fs) * 0.5f - px(0.5f)),
                            fade_col(st_col, 0.95f), st_text.c_str());
                float xnext = sp.x + pw + px(10.0f);
                if (st.found && st.player_count > 1)
                {
                    char pb[48];
                    snprintf(pb, sizeof(pb), "联机 · %d 人", st.player_count);
                    xnext += draw_tag(dl, xnext, sy + px(3.0f), pb, tag_orange_text(), tag_orange_bg(), tag_orange_border()) + px(8.0f);
                }
                if (st.found)
                {
                    std::string sum = "第 " + std::to_string(st.day) + " 天 · 第 " + std::to_string(st.cycle) + " 班 · 资金 " +
                                      u8(format_money(st.money)) + " · 配额 " + u8(format_money(st.quota_earned)) + " / " +
                                      u8(format_money(st.quota));
                    dl->AddText(font_regular(), px(12.0f), ImVec2(xnext + px(2.0f), sy + px(5.0f)), kTextSecondary,
                                ellipsize(font_regular(), px(12.0f), sum, content_left + content_w - xnext - px(4.0f)).c_str());
                }
                if (st.busy || g_ui.action_pending)
                {
                    std::string busy = "正在处理…";
                    dl->AddText(font_bold(), px(12.0f), ImVec2(content_left + pw + px(16.0f), sy + px(5.0f)), kAccentOrange, busy.c_str());
                }
            }
            // source line
            {
                std::string src;
                if (!st.found)
                    src = "当前进度：等待进入游戏世界";
                else if (st.source_desc.empty())
                    src = "当前进度：新开局（尚未保存 / 读取）";
                else
                    src = "当前进度：" + u8(st.source_desc);
                dl->AddText(font_regular(), px(11.5f), ImVec2(content_left + px(2.0f), sy + px(34.0f)), kTextTertiary,
                            ellipsize(font_regular(), px(11.5f), src, content_w - px(4.0f)).c_str());
            }
            // divider
            float div_y = p0.y + px(148.0f);
            dl->AddLine(ImVec2(content_left, div_y), ImVec2(content_left + content_w, div_y), ink(22), px(1.0f));

            // ---- Tabs (segmented control) ----
            float tabs_y = div_y + px(12.0f);
            {
                const char* tab_labels[3] = {"手动存档", "自动存档", "备份与回收站"};
                float seg_w = px(148.0f);
                float seg_h = px(36.0f);
                dl->AddRectFilled(ImVec2(content_left, tabs_y), ImVec2(content_left + seg_w * 3.0f, tabs_y + seg_h),
                                  kTabTrackBg, seg_h * 0.5f);
                dl->AddRect(ImVec2(content_left, tabs_y), ImVec2(content_left + seg_w * 3.0f, tabs_y + seg_h),
                            kTabTrackBorder, seg_h * 0.5f, px(1.0f));
                for (int i = 0; i < 3; ++i)
                {
                    ImGui::PushID(100 + i);
                    ImVec2 tp(content_left + seg_w * i, tabs_y);
                    ImGui::SetCursorScreenPos(tp);
                    bool clicked = ImGui::InvisibleButton("##tab", ImVec2(seg_w, seg_h));
                    bool hov = ImGui::IsItemHovered();
                    ImGui::PopID();
                    bool active = static_cast<int>(g_ui.tab) == i;
                    if (active)
                    {
                        dl->AddRectFilled(ImVec2(tp.x + px(2.0f), tp.y + px(2.0f)), ImVec2(tp.x + seg_w - px(2.0f), tp.y + seg_h - px(2.0f)),
                                          kTabActiveBg, (seg_h - px(4.0f)) * 0.5f);
                        dl->AddRect(ImVec2(tp.x + px(2.0f), tp.y + px(2.0f)), ImVec2(tp.x + seg_w - px(2.0f), tp.y + seg_h - px(2.0f)),
                                    kTabActiveBorder, (seg_h - px(4.0f)) * 0.5f, px(1.0f));
                    }
                    ImU32 tc = active ? kTextPrimary : (hov ? kTextSecondary : kTextTertiary);
                    float fs = px(12.5f);
                    float tw = text_w(font_bold(), fs, tab_labels[i]);
                    dl->AddText(font_bold(), fs, ImVec2(tp.x + (seg_w - tw) * 0.5f, tp.y + (seg_h - fs) * 0.5f - px(0.5f)), tc, tab_labels[i]);
                    if (clicked && static_cast<int>(g_ui.tab) != i)
                    {
                        g_ui.tab = static_cast<Tab>(i);
                        g_ui.reset_scroll = true;
                    }
                }
                // track behind tabs: draw before? We drew transparent track missing; draw a track rectangle now would cover text. Draw earlier impossible now; draw outline only under? skip track fill or draw only border behind not available. We'll leave active pill + no track; fine.
                const char* hint = "";
                if (g_ui.tab == Tab::Manual) hint = "8 个手动栏位 · 备注名可自定义";
                else if (g_ui.tab == Tab::Auto) hint = "返回大厅时自动保存 · 写满 8 个后覆盖最早一份";
                else hint = "备份与回收站 · 可恢复已删除或覆盖前的存档";
                float hfs = px(11.0f);
                float hw = text_w(font_regular(), hfs, hint);
                dl->AddText(font_regular(), hfs, ImVec2(content_left + content_w - hw, tabs_y + (seg_h - hfs) * 0.5f - px(0.5f)),
                            kTextTertiary, hint);
            }

            // Draw segmented control track outline? Already active pill; add subtle full track behind is skipped.

            // ---- Content ----
            float content_top = tabs_y + px(36.0f) + px(14.0f);
            float footer_y = p0.y + win_h - px(44.0f);
            float content_h = footer_y - px(8.0f) - content_top;
            if (content_h < px(120.0f)) content_h = px(120.0f);

            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
            ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, px(10.0f));
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0, 0, 0, 0));
            ImGui::SetCursorScreenPos(ImVec2(content_left, content_top));
            ImGui::BeginChild("##list", ImVec2(content_w, content_h), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
            if (g_ui.reset_scroll)
            {
                ImGui::SetScrollY(0.0f);
                g_ui.reset_scroll = false;
            }

            // Cursor position inside a scrolled child already includes -ScrollY; using it as the
            // origin makes the custom-drawn rows move with the mouse wheel and scrollbar.
            ImVec2 origin = ImGui::GetCursorScreenPos();
            float list_w = content_w - px(14.0f); // keep the scrollbar gutter clear
            if (list_w < px(100.0f)) list_w = content_w;
            float total_h = 0.0f;
            if (g_ui.tab == Tab::Manual || g_ui.tab == Tab::Auto)
            {
                total_h = draw_list_tab(st, origin, list_w, content_h);
            }
            else
            {
                total_h = draw_backup_tab(st, origin, list_w);
            }
            ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + total_h));
            ImGui::Dummy(ImVec2(list_w, px(2.0f)));

            ImGui::EndChild();
            ImGui::PopStyleColor(2);
            ImGui::PopStyleVar(2);

            // ---- Footer ----
            dl->AddLine(ImVec2(content_left, footer_y), ImVec2(content_left + content_w, footer_y), ink(18), px(1.0f));
            dl->AddText(font_regular(), px(10.5f), ImVec2(content_left, footer_y + px(10.0f)), kTextTertiary,
                        "F5 开关面板 · Esc 关闭 · 仅房主可在航站楼大厅（未开登机口）存读档 · 覆盖前自动备份");
            {
                std::string path = "存档目录：" + u8(storage::saves_dir());
                float pw = text_w(font_regular(), px(10.5f), path.c_str());
                dl->AddText(font_regular(), px(10.5f), ImVec2(content_left + content_w - pw, footer_y + px(10.0f)), kTextTertiary,
                            ellipsize(font_regular(), px(10.5f), path, content_w * 0.55f).c_str());
            }

            // popups
            if (g_ui.pending_open)
            {
                ImGui::OpenPopup(g_ui.pending_open);
                g_ui.modal_opened = true;
                g_ui.pending_open = nullptr;
            }
            bool modal_was_active = (g_ui.modal != Modal::None);
            draw_modals(st);

            // Do not let the same Escape press close both the active dialog and the whole panel.
            if (!modal_was_active && g_ui.modal == Modal::None && ImGui::IsKeyPressed(ImGuiKey_Escape, false))
                g_ui_open.store(false);

            ImGui::End();
            ImGui::PopStyleColor();
            ImGui::PopStyleVar(3);
        }

        // ---- frame entry ----
        bool overlay_needed()
        {
            if (g_ui_open.load()) return true;
            // One extra frame after closing so draw_overlay_frame can clear modal state and
            // let ImGui tear down any popup; otherwise a stale dialog can reappear on reopen.
            if (g_ui.was_open) return true;
            if (!g_ui.toasts.empty()) return true;
            game::Status st = game::get_status();
            return st.message_seq != g_ui.last_seen_seq;
        }

        void draw_overlay_frame()
        {
            ImGuiIO& io = ImGui::GetIO();
            io.MouseDrawCursor = g_ui_open.load();
            double now = ImGui::GetTime();
            game::Status st = game::get_status();
            bool open = g_ui_open.load();
            if (open && !g_ui.was_open)
            {
                g_ui.open_time = now;
                g_ui.reset_scroll = true;
                refresh_metas();
                refresh_backup_lists();
            }
            if (!open && g_ui.was_open)
            {
                // Closed via F5 / X while a dialog might still be pending: clear modal bookkeeping.
                g_ui.modal = Modal::None;
                g_ui.modal_opened = false;
                g_ui.pending_open = nullptr;
            }
            poll_events(st, open, now);
            if (open)
                draw_ui(st);
            draw_toasts();
            g_ui.was_open = open;
        }
        LRESULT CALLBACK overlay_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
        {
            if ((msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && wp == VK_F5)
            {
                bool now = !g_ui_open.load();
                g_ui_open.store(now);
                return 0;
            }
            if (g_ui_open.load())
            {
                switch (msg)
                {
                case WM_MOUSEMOVE:
                case WM_LBUTTONDOWN:
                case WM_LBUTTONUP:
                case WM_LBUTTONDBLCLK:
                case WM_RBUTTONDOWN:
                case WM_RBUTTONUP:
                case WM_RBUTTONDBLCLK:
                case WM_MBUTTONDOWN:
                case WM_MBUTTONUP:
                case WM_MBUTTONDBLCLK:
                case WM_MOUSEWHEEL:
                case WM_MOUSEHWHEEL:
                case WM_KEYDOWN:
                case WM_KEYUP:
                case WM_SYSKEYDOWN:
                case WM_SYSKEYUP:
                case WM_CHAR:
                case WM_UNICHAR:
                case WM_IME_CHAR:
                case WM_IME_STARTCOMPOSITION:
                case WM_IME_COMPOSITION:
                case WM_IME_ENDCOMPOSITION:
                case WM_INPUT:
                case WM_INPUT_DEVICE_CHANGE:
                {
                    if (msg != WM_INPUT && msg != WM_INPUT_DEVICE_CHANGE)
                    {
                        std::lock_guard<std::mutex> lk(g_input_mutex);
                        if (g_input_queue.size() > 512)
                            g_input_queue.erase(g_input_queue.begin(), g_input_queue.begin() + 256);
                        g_input_queue.push_back({msg, wp, lp});
                    }
                    return 0;
                }
                case WM_SETCURSOR:
                    SetCursor(nullptr);
                    return TRUE;
                default:
                    break;
                }
            }
            return CallWindowProcW(g_orig_wndproc, hwnd, msg, wp, lp);
        }

        int srv_alloc_index()
        {
            if (!g_srv_free.empty())
            {
                int idx = g_srv_free.back();
                g_srv_free.pop_back();
                return idx;
            }
            if (g_srv_next < 64)
                return g_srv_next++;
            return 0;
        }

        void srv_alloc_cb(ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE* out_cpu, D3D12_GPU_DESCRIPTOR_HANDLE* out_gpu)
        {
            int idx = srv_alloc_index();
            D3D12_CPU_DESCRIPTOR_HANDLE cpu = g_srv_heap->GetCPUDescriptorHandleForHeapStart();
            cpu.ptr += static_cast<SIZE_T>(idx) * g_srv_inc;
            D3D12_GPU_DESCRIPTOR_HANDLE gpu = g_srv_heap->GetGPUDescriptorHandleForHeapStart();
            gpu.ptr += static_cast<UINT64>(idx) * g_srv_inc;
            if (out_cpu) *out_cpu = cpu;
            if (out_gpu) *out_gpu = gpu;
        }

        void srv_free_cb(ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE cpu, D3D12_GPU_DESCRIPTOR_HANDLE)
        {
            if (!g_srv_heap || g_srv_inc == 0) return;
            D3D12_CPU_DESCRIPTOR_HANDLE base = g_srv_heap->GetCPUDescriptorHandleForHeapStart();
            if (cpu.ptr >= base.ptr)
            {
                int idx = static_cast<int>((cpu.ptr - base.ptr) / g_srv_inc);
                if (idx >= 0 && idx < 64)
                    g_srv_free.push_back(idx);
            }
        }

        float compute_ui_scale(HWND hwnd, float w, float h)
        {
            float dpi = ImGui_ImplWin32_GetDpiScaleForHwnd(hwnd);
            if (dpi < 0.6f || dpi > 4.0f) dpi = 1.0f;
            if (w < 320.0f || h < 200.0f)
            {
                RECT rc{};
                GetClientRect(hwnd, &rc);
                w = static_cast<float>(rc.right - rc.left);
                h = static_cast<float>(rc.bottom - rc.top);
                if (w < 320.0f) w = 1920.0f;
                if (h < 200.0f) h = 1080.0f;
            }
            // Resolution-relative scaling with a readability boost, then clamped so the
            // 980x680 design panel always fits on screen with comfortable margins.
            float res_ratio = std::min(w / 1920.0f, h / 1080.0f);
            float s = res_ratio * 1.30f * dpi;
            if (s < 1.0f) s = 1.0f;
            float max_fit = std::min(w / 1080.0f, h / 760.0f);
            if (max_fit < 0.55f) max_fit = 0.55f;
            if (s > max_fit) s = max_fit;
            if (s < 0.55f) s = 0.55f;
            return s;
        }

        void style_setup(float scale)
        {
            ImGuiStyle& st = ImGui::GetStyle();
            if (g_dark_theme)
                ImGui::StyleColorsDark();
            else
                ImGui::StyleColorsLight();
            st.WindowRounding = px(22);
            st.ChildRounding = px(16);
            st.FrameRounding = px(10);
            st.PopupRounding = px(22);
            st.GrabRounding = px(8);
            st.ScrollbarRounding = px(5);
            st.WindowBorderSize = 0.0f;
            st.ChildBorderSize = 0.0f;
            st.PopupBorderSize = px(1.0f);
            st.FrameBorderSize = px(1.0f);
            st.WindowPadding = ImVec2(0, 0);
            st.FramePadding = ImVec2(px(12), px(9));
            st.ItemSpacing = ImVec2(px(10), px(8));
            st.ScrollbarSize = px(10);

            st.Colors[ImGuiCol_Text] = vcol(kTextPrimary);
            st.Colors[ImGuiCol_TextDisabled] = vcol(kTextTertiary);
            st.Colors[ImGuiCol_WindowBg] = ImVec4(0, 0, 0, 0);
            st.Colors[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
            st.Colors[ImGuiCol_PopupBg] = g_dark_theme ? ImVec4(0.106f, 0.118f, 0.157f, 0.992f)
                                                       : ImVec4(0.992f, 0.993f, 0.996f, 1.0f);
            st.Colors[ImGuiCol_Border] = vcol(ink(48));
            st.Colors[ImGuiCol_FrameBg] = vcol(ink(16));
            st.Colors[ImGuiCol_FrameBgHovered] = vcol(ink(30));
            st.Colors[ImGuiCol_FrameBgActive] = vcol(ink(22));
            st.Colors[ImGuiCol_Button] = vcol(kAccentBlue);
            st.Colors[ImGuiCol_ButtonHovered] = g_dark_theme ? ImVec4(0.12f, 0.57f, 1.0f, 1.0f) : ImVec4(0.08f, 0.55f, 1.0f, 1.0f);
            st.Colors[ImGuiCol_ButtonActive] = g_dark_theme ? ImVec4(0.04f, 0.43f, 0.86f, 1.0f) : ImVec4(0.0f, 0.36f, 0.78f, 1.0f);
            st.Colors[ImGuiCol_Header] = vcol(ink(20));
            st.Colors[ImGuiCol_HeaderHovered] = vcol(ink(32));
            st.Colors[ImGuiCol_HeaderActive] = vcol(ink(42));
            st.Colors[ImGuiCol_CheckMark] = vcol(kAccentBlue);
            st.Colors[ImGuiCol_TextSelectedBg] = g_dark_theme ? ImVec4(0.04f, 0.52f, 1.0f, 0.35f) : ImVec4(0.0f, 0.48f, 1.0f, 0.22f);
            st.Colors[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
            st.Colors[ImGuiCol_ScrollbarGrab] = vcol(ink(78));
            st.Colors[ImGuiCol_ScrollbarGrabHovered] = vcol(ink(122));
            st.Colors[ImGuiCol_ScrollbarGrabActive] = vcol(ink(165));
            st.Colors[ImGuiCol_Separator] = vcol(ink(24));
            st.Colors[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0.38f);
            (void)scale;
        }

        void ensure_imgui(HWND hwnd)
        {
            if (g_imgui_created) return;
            IMGUI_CHECKVERSION();
            ImGui::CreateContext();
            ImGuiIO& io = ImGui::GetIO();
            io.IniFilename = nullptr;
            io.LogFilename = nullptr;
            io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
            io.MouseDrawCursor = true;

            apply_palette(false);
            RECT init_rc{};
            GetClientRect(hwnd, &init_rc);
            g_ui_scale = compute_ui_scale(hwnd, static_cast<float>(init_rc.right - init_rc.left),
                                          static_cast<float>(init_rc.bottom - init_rc.top));
            float base_size = 16.0f * g_ui_scale;
            const wchar_t* regular_candidates[] = {
                L"C:\\Windows\\Fonts\\msyh.ttc",
                L"C:\\Windows\\Fonts\\msyh.ttf",
                L"C:\\Windows\\Fonts\\simhei.ttf",
                L"C:\\Windows\\Fonts\\simsun.ttc",
                L"C:\\Windows\\Fonts\\Deng.ttf"};
            const wchar_t* bold_candidates[] = {
                L"C:\\Windows\\Fonts\\msyhbd.ttc",
                L"C:\\Windows\\Fonts\\msyhbd.ttf",
                L"C:\\Windows\\Fonts\\msyh.ttc",
                L"C:\\Windows\\Fonts\\simhei.ttf"};
            ImFont* font = nullptr;
            for (const wchar_t* fp : regular_candidates)
            {
                std::string p = storage::to_utf8(fp);
                if (GetFileAttributesW(fp) == INVALID_FILE_ATTRIBUTES) continue;
                font = io.Fonts->AddFontFromFileTTF(p.c_str(), base_size, nullptr, io.Fonts->GetGlyphRangesChineseFull());
                if (font) break;
            }
            ImFont* bold = nullptr;
            for (const wchar_t* fp : bold_candidates)
            {
                std::string p = storage::to_utf8(fp);
                if (GetFileAttributesW(fp) == INVALID_FILE_ATTRIBUTES) continue;
                bold = io.Fonts->AddFontFromFileTTF(p.c_str(), base_size, nullptr, io.Fonts->GetGlyphRangesChineseFull());
                if (bold) break;
            }
            if (!font)
            {
                font = io.Fonts->AddFontDefault();
                storage::log_line(L"[overlay] no Chinese system font found, using default font");
            }
            if (!bold) bold = font;
            g_font_regular = font;
            g_font_bold = bold;
            style_setup(g_ui_scale);
            ImGui_ImplWin32_Init(hwnd);
            g_imgui_created = true;
            storage::log_line(L"[overlay] ImGui context created");
        }

        void wait_d12_idle()
        {
            if (!g_fence || !g_cmd_queue) return;
            if (g_fence->GetCompletedValue() < g_fence_value)
            {
                g_fence->SetEventOnCompletion(g_fence_value, g_fence_event);
                WaitForSingleObject(g_fence_event, 3000);
            }
        }

        void d12_release_backbuffers()
        {
            for (int i = 0; i < 8; ++i)
            {
                if (g_backbuffers[i])
                {
                    g_backbuffers[i]->Release();
                    g_backbuffers[i] = nullptr;
                }
            }
        }

        void STDMETHODCALLTYPE hook_execute_command_lists(ID3D12CommandQueue* queue, UINT num_lists, ID3D12CommandList* const* lists)
        {
            if (!g_cmd_queue && queue)
            {
                g_cmd_queue = queue;
                g_cmd_queue->AddRef();
                storage::log_line(L"[overlay] D3D12 game command queue captured");
            }
            g_orig_exec(queue, num_lists, lists);
        }

        bool install_execute_hook(ID3D12Device* device)
        {
            if (g_exec_hook_installed) return true;
            ID3D12CommandQueue* tmp = nullptr;
            D3D12_COMMAND_QUEUE_DESC qd{};
            qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
            HRESULT hr = device->CreateCommandQueue(&qd, IID_PPV_ARGS(&tmp));
            if (FAILED(hr) || !tmp)
            {
                storage::log_line(L"[overlay] failed to create temp D3D12 command queue for vtable discovery");
                return false;
            }
            void** vt = *reinterpret_cast<void***>(tmp);
            void* target = vt[10];
            tmp->Release();
            MH_STATUS st = MH_CreateHook(target, reinterpret_cast<LPVOID>(&hook_execute_command_lists), reinterpret_cast<LPVOID*>(&g_orig_exec));
            if (st != MH_OK)
            {
                wchar_t buf[96];
                swprintf_s(buf, L"[overlay] MH_CreateHook(ExecuteCommandLists) failed: %d", static_cast<int>(st));
                storage::log_line(buf);
                return false;
            }
            st = MH_EnableHook(target);
            if (st != MH_OK)
            {
                storage::log_line(L"[overlay] MH_EnableHook(ExecuteCommandLists) failed");
                return false;
            }
            g_exec_hook_installed = true;
            storage::log_line(L"[overlay] ExecuteCommandLists hook installed, waiting for game queue");
            return true;
        }

        bool init_d3d12_backend(IDXGISwapChain* sc)
        {
            if (!g_d12_resources_inited)
            {
                if (FAILED(sc->GetDevice(IID_PPV_ARGS(&g_d12_device))) || !g_d12_device)
                    return false;
                DXGI_SWAP_CHAIN_DESC desc{};
                sc->GetDesc(&desc);
                g_swap_format = desc.BufferDesc.Format;
                g_buffer_count = desc.BufferCount;
                if (g_buffer_count < 1) g_buffer_count = 1;
                if (g_buffer_count > 8) g_buffer_count = 8;

                sc->QueryInterface(IID_PPV_ARGS(&g_swapchain3));

                D3D12_DESCRIPTOR_HEAP_DESC sd{};
                sd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
                sd.NumDescriptors = 64;
                sd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
                if (FAILED(g_d12_device->CreateDescriptorHeap(&sd, IID_PPV_ARGS(&g_srv_heap))))
                    return false;
                g_srv_inc = g_d12_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

                D3D12_DESCRIPTOR_HEAP_DESC rd{};
                rd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
                rd.NumDescriptors = 8;
                if (FAILED(g_d12_device->CreateDescriptorHeap(&rd, IID_PPV_ARGS(&g_rtv_heap))))
                    return false;
                g_rtv_inc = g_d12_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

                if (FAILED(g_d12_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&g_cmd_alloc))))
                    return false;
                if (FAILED(g_d12_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_cmd_alloc, nullptr, IID_PPV_ARGS(&g_cmd_list))))
                    return false;
                g_cmd_list->Close();
                if (FAILED(g_d12_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_fence))))
                    return false;
                g_fence_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
                g_d12_resources_inited = true;
                storage::log_line(L"[overlay] D3D12 resources created");
            }

            if (!g_exec_hook_installed)
                install_execute_hook(g_d12_device);

            if (!g_d12_imgui_inited && g_cmd_queue)
            {
                ImGui_ImplDX12_InitInfo info{};
                info.Device = g_d12_device;
                info.CommandQueue = g_cmd_queue;
                info.NumFramesInFlight = g_buffer_count < 2 ? 2 : g_buffer_count;
                info.RTVFormat = g_swap_format;
                info.DSVFormat = DXGI_FORMAT_UNKNOWN;
                info.SrvDescriptorHeap = g_srv_heap;
                info.SrvDescriptorAllocFn = &srv_alloc_cb;
                info.SrvDescriptorFreeFn = &srv_free_cb;
                if (!ImGui_ImplDX12_Init(&info))
                {
                    storage::log_line(L"[overlay] ImGui_ImplDX12_Init failed");
                    return false;
                }
                g_d12_imgui_inited = true;
                storage::log_line(L"[overlay] ImGui DX12 backend initialized");
            }
            return true;
        }

        void release_d3d11_rtv()
        {
            if (g_d11_rtv) { g_d11_rtv->Release(); g_d11_rtv = nullptr; }
            if (g_d11_bb) { g_d11_bb->Release(); g_d11_bb = nullptr; }
        }

        bool init_d3d11_backend(IDXGISwapChain* sc)
        {
            if (!g_d11_device)
            {
                if (FAILED(sc->GetDevice(IID_PPV_ARGS(&g_d11_device))) || !g_d11_device)
                    return false;
                g_d11_device->GetImmediateContext(&g_d11_ctx);
                if (!g_d11_ctx) return false;
                if (!ImGui_ImplDX11_Init(g_d11_device, g_d11_ctx))
                {
                    storage::log_line(L"[overlay] ImGui_ImplDX11_Init failed");
                    return false;
                }
                storage::log_line(L"[overlay] ImGui DX11 backend initialized");
            }
            return true;
        }

        void setup_from_swapchain(IDXGISwapChain* sc)
        {
            DXGI_SWAP_CHAIN_DESC desc{};
            if (FAILED(sc->GetDesc(&desc)) || !desc.OutputWindow)
                return;
            if (!g_hwnd)
            {
                g_hwnd = desc.OutputWindow;
                ensure_imgui(g_hwnd);
                g_orig_wndproc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&overlay_wndproc)));
                storage::log_line(L"[overlay] window subclassed");
            }
            if (g_backend == 0)
            {
                ID3D12Device* d12 = nullptr;
                if (SUCCEEDED(sc->GetDevice(IID_PPV_ARGS(&d12))) && d12)
                {
                    d12->Release();
                    g_backend = 2;
                    storage::log_line(L"[overlay] detected D3D12 swapchain");
                }
                else
                {
                    ID3D11Device* d11 = nullptr;
                    if (SUCCEEDED(sc->GetDevice(IID_PPV_ARGS(&d11))) && d11)
                    {
                        d11->Release();
                        g_backend = 1;
                        storage::log_line(L"[overlay] detected D3D11 swapchain");
                    }
                }
            }
            if (g_backend == 2)
                init_d3d12_backend(sc);
            else if (g_backend == 1)
                init_d3d11_backend(sc);
        }

        bool render_frame_common_setup(HWND hwnd)
        {
            if (hwnd != g_hwnd || !g_imgui_created) return false;
            // Drain input queue from WndProc
            std::vector<InputEv> evs;
            {
                std::lock_guard<std::mutex> lk(g_input_mutex);
                evs.swap(g_input_queue);
            }
            for (const auto& ev : evs)
                ImGui_ImplWin32_WndProcHandler(g_hwnd, ev.msg, ev.wp, ev.lp);

            // Adapt UI scale to the current client size / DPI and follow the saved theme.
            {
                RECT rc{};
                GetClientRect(g_hwnd, &rc);
                float cw = static_cast<float>(rc.right - rc.left);
                float ch = static_cast<float>(rc.bottom - rc.top);
                float ns = compute_ui_scale(g_hwnd, cw, ch);
                bool changed = false;
                if (ns > g_ui_scale + 0.004f || ns < g_ui_scale - 0.004f)
                {
                    g_ui_scale = ns;
                    changed = true;
                }
                bool dark = game::get_dark_theme();
                if (dark != g_dark_theme)
                {
                    apply_palette(dark);
                    changed = true;
                }
                if (changed)
                    style_setup(g_ui_scale);
            }

            if (g_ui_open.load())
            {
                ClipCursor(nullptr);
                ImGui::GetIO().MouseDrawCursor = true;
            }
            ImGui_ImplWin32_NewFrame();
            return true;
        }

        void render_d3d12(IDXGISwapChain* sc)
        {
            if (!g_d12_imgui_inited || !g_cmd_queue || !g_cmd_list) return;
            DXGI_SWAP_CHAIN_DESC desc{};
            if (FAILED(sc->GetDesc(&desc))) return;
            HWND hwnd = desc.OutputWindow;
            // Feed input before backend NewFrame
            bool ok = render_frame_common_setup(hwnd);
            if (!ok) return;
            ImGui_ImplDX12_NewFrame();
            ImGui::NewFrame();
            draw_overlay_frame();
            ImGui::Render();

            // wait for our previous frame
            wait_d12_idle();

            UINT idx = 0;
            if (g_swapchain3) idx = g_swapchain3->GetCurrentBackBufferIndex();
            if (idx >= 8) idx = 0;
            ID3D12Resource* bb = nullptr;
            if (FAILED(sc->GetBuffer(idx, IID_PPV_ARGS(&bb))) || !bb) return;

            if (!g_backbuffers[idx])
            {
                D3D12_CPU_DESCRIPTOR_HANDLE h = g_rtv_heap->GetCPUDescriptorHandleForHeapStart();
                h.ptr += static_cast<SIZE_T>(idx) * g_rtv_inc;
                g_d12_device->CreateRenderTargetView(bb, nullptr, h);
                bb->AddRef();
                g_backbuffers[idx] = bb;
            }
            D3D12_CPU_DESCRIPTOR_HANDLE rtv = g_rtv_heap->GetCPUDescriptorHandleForHeapStart();
            rtv.ptr += static_cast<SIZE_T>(idx) * g_rtv_inc;

            if (FAILED(g_cmd_alloc->Reset()))
            {
                bb->Release();
                return;
            }
            if (FAILED(g_cmd_list->Reset(g_cmd_alloc, nullptr)))
            {
                bb->Release();
                return;
            }
            D3D12_RESOURCE_BARRIER bar{};
            bar.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            bar.Transition.pResource = bb;
            bar.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            bar.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
            bar.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
            g_cmd_list->ResourceBarrier(1, &bar);

            ID3D12DescriptorHeap* heaps[] = {g_srv_heap};
            g_cmd_list->SetDescriptorHeaps(1, heaps);
            g_cmd_list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
            ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), g_cmd_list);

            bar.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
            bar.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
            g_cmd_list->ResourceBarrier(1, &bar);
            if (SUCCEEDED(g_cmd_list->Close()))
            {
                ID3D12CommandList* lists[] = {g_cmd_list};
                g_orig_exec(g_cmd_queue, 1, lists);
                g_cmd_queue->Signal(g_fence, ++g_fence_value);
            }
            bb->Release();
        }

        void render_d3d11(IDXGISwapChain* sc)
        {
            DXGI_SWAP_CHAIN_DESC desc{};
            if (FAILED(sc->GetDesc(&desc))) return;
            HWND hwnd = desc.OutputWindow;
            if (!render_frame_common_setup(hwnd)) return;
            ImGui_ImplDX11_NewFrame();
            ImGui::NewFrame();
            draw_overlay_frame();
            ImGui::Render();

            ID3D11Texture2D* bb = nullptr;
            if (FAILED(sc->GetBuffer(0, IID_PPV_ARGS(&bb))) || !bb) return;
            if (!g_d11_rtv || g_d11_bb != bb)
            {
                release_d3d11_rtv();
                if (FAILED(g_d11_device->CreateRenderTargetView(bb, nullptr, &g_d11_rtv)))
                {
                    bb->Release();
                    return;
                }
                g_d11_bb = bb;
                g_d11_bb->AddRef();
            }
            ID3D11RenderTargetView* rtvs[] = {g_d11_rtv};
            g_d11_ctx->OMSetRenderTargets(1, rtvs, nullptr);
            ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
            ID3D11RenderTargetView* null_rtv = nullptr;
            g_d11_ctx->OMSetRenderTargets(1, &null_rtv, nullptr);
            bb->Release();
        }

        HRESULT WINAPI hook_present(IDXGISwapChain* swap_chain, UINT sync_interval, UINT flags)
        {
            if (swap_chain && !g_backend)
                setup_from_swapchain(swap_chain);
            else if (swap_chain && g_backend == 2 && !g_d12_imgui_inited)
                init_d3d12_backend(swap_chain);

            // Only touch the backbuffer while the panel is visible, so the game's
            // own rendering path stays untouched whenever the overlay is closed.
            if (overlay_needed())
            {
                if (g_backend == 2 && g_d12_imgui_inited)
                    render_d3d12(swap_chain);
                else if (g_backend == 1 && g_d11_device)
                    render_d3d11(swap_chain);
            }

            return g_orig_present(swap_chain, sync_interval, flags);
        }

        HRESULT WINAPI hook_resize_buffers(IDXGISwapChain* swap_chain, UINT buffer_count, UINT width, UINT height, DXGI_FORMAT new_format, UINT flags)
        {
            if (g_backend == 2)
            {
                wait_d12_idle();
                d12_release_backbuffers();
                HRESULT hr = g_orig_resize(swap_chain, buffer_count, width, height, new_format, flags);
                if (g_d12_imgui_inited && new_format != g_swap_format)
                {
                    g_swap_format = new_format;
                    ImGui_ImplDX12_InvalidateDeviceObjects();
                }
                return hr;
            }
            if (g_backend == 1)
            {
                release_d3d11_rtv();
                return g_orig_resize(swap_chain, buffer_count, width, height, new_format, flags);
            }
            return g_orig_resize(swap_chain, buffer_count, width, height, new_format, flags);
        }

        bool install_present_hooks()
        {
            if (g_orig_present && g_orig_resize)
                return true;
            MH_STATUS st = MH_Initialize();
            if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED)
            {
                storage::log_line(L"[overlay] MH_Initialize failed");
                return false;
            }
            // Dummy WARP device + swapchain only to read the IDXGISwapChain vtable.
            WNDCLASSEXW wc{};
            wc.cbSize = sizeof(wc);
            wc.lpfnWndProc = DefWindowProcW;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.lpszClassName = L"TJSaveKitHookWindow";
            RegisterClassExW(&wc);
            HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0, 16, 16, nullptr, nullptr, wc.hInstance, nullptr);
            if (!hwnd)
            {
                storage::log_line(L"[overlay] dummy window creation failed");
                return false;
            }
            DXGI_SWAP_CHAIN_DESC sd{};
            sd.BufferCount = 1;
            sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            sd.OutputWindow = hwnd;
            sd.SampleDesc.Count = 1;
            sd.Windowed = TRUE;
            sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
            IDXGISwapChain* sc = nullptr;
            ID3D11Device* dev = nullptr;
            ID3D11DeviceContext* ctx = nullptr;
            D3D_FEATURE_LEVEL fl{};
            HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &sd, &sc, &dev, &fl, &ctx);
            if (FAILED(hr) || !sc)
            {
                storage::log_line(L"[overlay] dummy WARP swapchain creation failed, retrying with hardware driver");
                if (sc) { sc->Release(); sc = nullptr; }
                if (ctx) { ctx->Release(); ctx = nullptr; }
                if (dev) { dev->Release(); dev = nullptr; }
                hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &sd, &sc, &dev, &fl, &ctx);
            }
            if (FAILED(hr) || !sc)
            {
                storage::log_line(L"[overlay] dummy swapchain creation failed");
                if (hwnd) DestroyWindow(hwnd);
                return false;
            }
            void** vt = *reinterpret_cast<void***>(sc);
            void* target_present = vt[8];
            void* target_resize = vt[13];
            sc->Release();
            if (ctx) ctx->Release();
            if (dev) dev->Release();
            DestroyWindow(hwnd);

            static bool s_hooks_created = false;
            if (!s_hooks_created)
            {
                if (MH_CreateHook(target_present, reinterpret_cast<LPVOID>(&hook_present), reinterpret_cast<LPVOID*>(&g_orig_present)) != MH_OK)
                {
                    storage::log_line(L"[overlay] MH_CreateHook(Present) failed");
                    return false;
                }
                if (MH_CreateHook(target_resize, reinterpret_cast<LPVOID>(&hook_resize_buffers), reinterpret_cast<LPVOID*>(&g_orig_resize)) != MH_OK)
                {
                    storage::log_line(L"[overlay] MH_CreateHook(ResizeBuffers) failed");
                    return false;
                }
                s_hooks_created = true;
            }
            MH_EnableHook(MH_ALL_HOOKS);
            storage::log_line(L"[overlay] Present/ResizeBuffers hooks enabled");
            return true;
        }
    }

    void start()
    {
        static std::once_flag once;
        std::call_once(once, []() {
            std::thread([]() {
                for (int attempt = 0; attempt < 180; ++attempt)
                {
                    if (install_present_hooks())
                        return;
                    Sleep(1000);
                }
                storage::log_line(L"[overlay] gave up installing present hooks");
            }).detach();
        });
    }

    bool is_ui_open()
    {
        return g_ui_open.load();
    }

    void log_startup_state()
    {
        storage::log_line(L"[overlay] startup state logged");
    }
}