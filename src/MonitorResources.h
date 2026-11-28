// SPDX-License-Identifier: MIT
#pragma once

#define IDI_MONITOR_LIGHT 130
#define IDI_MONITOR_DARK 131
#define IDD_RECONNECT 140
#define IDC_RECONNECT_ERROR 141
#define IDC_RECONNECT_ICON 142

#ifdef __cplusplus
#include <windows.h>

HWND createRetroWaveDialog(int resource, DLGPROC procedure, LPARAM context);
UINT retroWaveWindowDpi(HWND window);

class OplWindowIcons
{
public:
    void update(HWND window, bool dark, UINT dpi = 0);
    void clear(HWND window);

private:
    HICON small_ = nullptr;
    HICON large_ = nullptr;
    UINT dpi_ = 0;
    bool dark_ = false;
};
#endif
