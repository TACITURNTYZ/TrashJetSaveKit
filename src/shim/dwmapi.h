#pragma once
// Minimal stand-in for the Windows SDK <dwmapi.h> (trimmed SDK used for this
// build omits it). Only the DWM entry points used by Dear ImGui's Win32
// backend are declared; the real dwmapi.lib is linked.

#include <winapifamily.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct DWM_BLURBEHIND
{
    DWORD dwFlags;
    BOOL fEnable;
    HRGN hRgnBlur;
    BOOL fTransitionOnMaximized;
} DWM_BLURBEHIND, *PDWM_BLURBEHIND;

#define DWM_BB_ENABLE 0x00000001
#define DWM_BB_BLURREGION 0x00000002
#define DWM_BB_TRANSITIONONMAXIMIZED 0x00000004

HRESULT WINAPI DwmIsCompositionEnabled(BOOL* pfEnabled);
HRESULT WINAPI DwmGetColorizationColor(DWORD* pcrColorization, BOOL* pfOpaqueBlend);
HRESULT WINAPI DwmEnableBlurBehindWindow(HWND hWnd, const DWM_BLURBEHIND* pBlurBehind);

#ifdef __cplusplus
}
#endif