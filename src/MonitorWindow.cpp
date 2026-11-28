// SPDX-License-Identifier: MIT
#include <sdk/foobar2000-lite.h>
#include <sdk/core_api.h>
#include <sdk/coreDarkMode.h>
#include <sdk/initquit.h>
#include <sdk/menu.h>
#include <sdk/modeless_dialog.h>
#include <sdk/popup_message.h>

#include "Monitor.h"
#include "MonitorResources.h"

#include <commctrl.h>
#include <strsafe.h>

#include <algorithm>
#include <format>
#include <memory>

namespace
{
    constexpr int dialogId = 120;
    constexpr int statusId = 121;
    constexpr int tabsId = 122;
    constexpr int matrixId = 123;
    constexpr int displayLabelId = 124;
    constexpr int displayId = 125;
    constexpr int channelsId = 126;
    constexpr int detailsId = 127;
    constexpr int keyColumn = 1;
    constexpr SIZE minimumClientAt96{888, 520};
    constexpr UINT_PTR refreshTimer = 1;
    constexpr uint64_t highlightDuration = 350;
    constexpr const wchar_t * unknownValue = L"--";
    constexpr const wchar_t * channelFields[channelRegisterCount] = {
        L"Pitch low", L"Key and octave", L"Voice routing",
        L"Operator 1 mode", L"Operator 1 level", L"Operator 1 attack/decay", L"Operator 1 sustain/release", L"Operator 1 waveform",
        L"Operator 2 mode", L"Operator 2 level", L"Operator 2 attack/decay", L"Operator 2 sustain/release", L"Operator 2 waveform",
    };

    struct NamedRegister
    {
        uint16_t address;
        const wchar_t * name;
    };

    constexpr NamedRegister chipFields[] = {
        {0x105, L"Chip mode"}, {0x104, L"Four-operator pairs"}, {0x0bd, L"Percussion"}, {0x008, L"Note select"},
        {0x002, L"Timer 1"}, {0x003, L"Timer 2"}, {0x004, L"Timer control"}, {0x001, L"Bank 0 test"}, {0x101, L"Bank 1 test"},
    };

    void writeHex(wchar_t * output, unsigned value, int digits)
    {
        constexpr wchar_t hex[] = L"0123456789ABCDEF";
        for (int digit = digits - 1; digit >= 0; --digit)
        {
            output[digit] = hex[value & 15];
            value >>= 4;
        }
    }

    bool recentlyChanged(const MonitoredRegister & reg, uint64_t now)
    {
        return reg.changedAt && now < reg.changedAt + highlightDuration;
    }

    bool keyOn(unsigned value)
    {
        return value != MonitoredRegister::unknown && (value & 0x20) != 0;
    }

    bool highContrastEnabled()
    {
        HIGHCONTRASTW contrast{sizeof(contrast)};
        return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) && (contrast.dwFlags & HCF_HIGHCONTRASTON);
    }

    COLORREF highlightColor(bool dark, bool highContrast)
    {
        return highContrast ? GetSysColor(COLOR_HOTLIGHT) : dark ? RGB(125, 228, 165) : RGB(0, 112, 53);
    }

    COLORREF inactiveValueColor(bool dark, bool highContrast)
    {
        return highContrast ? GetSysColor(COLOR_GRAYTEXT) : dark ? RGB(156, 156, 156) : RGB(96, 96, 96);
    }

    template<typename Function>
    Function user32Function(const char * name)
    {
        return reinterpret_cast<Function>(GetProcAddress(GetModuleHandleW(L"user32.dll"), name));
    }

    class MonitorWindow
    {
    public:
        ~MonitorWindow()
        {
            if (window_)
                DestroyWindow(window_);
        }

        void show()
        {
            if (!window_)
            {
                darkMode_ = std::make_unique<fb2k::CCoreDarkModeHooks>();
                INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_TAB_CLASSES | ICC_LISTVIEW_CLASSES};
                InitCommonControlsEx(&controls);
                if (!createRetroWaveDialog(dialogId, dialogProcedure, reinterpret_cast<LPARAM>(this)))
                {
                    popup_message::g_show("Could not open the RetroWave monitor.", "RetroWave OPL3 Monitor");
                    return;
                }
            }
            ShowWindow(window_, IsIconic(window_) ? SW_RESTORE : SW_SHOW);
            SetForegroundWindow(window_);
        }

    private:
        static INT_PTR CALLBACK dialogProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
        {
            auto * self = reinterpret_cast<MonitorWindow *>(GetWindowLongPtrW(window, DWLP_USER));
            if (message == WM_INITDIALOG)
            {
                self = reinterpret_cast<MonitorWindow *>(lParam);
                self->window_ = window;
                SetWindowLongPtrW(window, DWLP_USER, reinterpret_cast<LONG_PTR>(self));
                self->initialize();
                return TRUE;
            }
            return self ? self->onMessage(message, wParam, lParam) : FALSE;
        }

        void initialize()
        {
            static const auto setDialogDpi = user32Function<decltype(&SetDialogDpiChangeBehavior)>("SetDialogDpiChangeBehavior");
            if (setDialogDpi)
                setDialogDpi(window_, DDC_DISABLE_ALL, DDC_DISABLE_ALL);
            darkMode_->AddDialogWithControls(window_);
            modeless_dialog_manager::g_add(window_);
            tabs_ = GetDlgItem(window_, tabsId);
            matrix_ = GetDlgItem(window_, matrixId);
            display_ = GetDlgItem(window_, displayId);
            channels_ = GetDlgItem(window_, channelsId);
            details_ = GetDlgItem(window_, detailsId);
            dpi_ = retroWaveWindowDpi(window_);
            updateFonts();
            icons_.update(window_, *darkMode_, dpi_);
            SetWindowPos(tabs_, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);

            TCITEMW tab{};
            tab.mask = TCIF_TEXT;
            wchar_t matrixTitle[] = L"Register Matrix";
            wchar_t commandsTitle[] = L"Commands";
            tab.pszText = matrixTitle;
            TabCtrl_InsertItem(tabs_, 0, &tab);
            tab.pszText = commandsTitle;
            TabCtrl_InsertItem(tabs_, 1, &tab);
            TabCtrl_SetCurSel(tabs_, 0);

            for (const auto heading : {L"Channel state", L"Chip controls"})
                SendMessageW(display_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(heading));
            SendMessageW(display_, CB_SETCURSEL, 0, 0);
            initializeList(channels_, {L"Channel", L"Key bit", L"Block", L"F-number", L"Outputs"});
            initializeList(details_, {L"Register", L"Value", L"State"});
            ListView_SetItemCount(channels_, oplChannelCount);
            selectedChannel_ = 0;
            ListView_SetItemState(channels_, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            port_ = {};
            sizeInitialWindow();
            showTab();
            SetTimer(window_, refreshTimer, 60, nullptr);
        }

        static void initializeList(HWND list, std::initializer_list<const wchar_t *> headings)
        {
            ListView_SetUnicodeFormat(list, TRUE);
            ListView_SetExtendedListViewStyle(list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_INFOTIP | LVS_EX_LABELTIP);
            int index = 0;
            for (const auto heading : headings)
            {
                LVCOLUMNW column{};
                column.mask = LVCF_TEXT;
                column.pszText = const_cast<wchar_t *>(heading);
                ListView_InsertColumn(list, index++, &column);
            }
        }

        INT_PTR onMessage(UINT message, WPARAM wParam, LPARAM lParam)
        {
            switch (message)
            {
            case WM_CLOSE:
                DestroyWindow(window_);
                return TRUE;
            case WM_DESTROY:
                KillTimer(window_, refreshTimer);
                modeless_dialog_manager::g_remove(window_);
                icons_.clear(window_);
                return TRUE;
            case WM_NCDESTROY:
                DeleteObject(matrixFont_);
                DeleteObject(dialogFont_);
                matrixFont_ = dialogFont_ = nullptr;
                window_ = nullptr;
                return FALSE;
            case WM_TIMER:
                if (wParam == refreshTimer && !IsIconic(window_) && IsWindowVisible(window_))
                    refresh();
                return TRUE;
            case WM_COMMAND:
                if (LOWORD(wParam) == IDCANCEL)
                {
                    DestroyWindow(window_);
                    return TRUE;
                }
                if (LOWORD(wParam) == displayId && HIWORD(wParam) == CBN_SELCHANGE)
                    showTab();
                return FALSE;
            case WM_NOTIFY:
                return onNotify(*reinterpret_cast<NMHDR *>(lParam));
            case WM_DRAWITEM:
                if (wParam == matrixId)
                    return paintMatrix(*reinterpret_cast<const DRAWITEMSTRUCT *>(lParam));
                return FALSE;
            case WM_GETMINMAXINFO:
                setMinimumSize(*reinterpret_cast<MINMAXINFO *>(lParam));
                return TRUE;
            case WM_SIZE:
                if (wParam != SIZE_MINIMIZED)
                    layout();
                return FALSE;
            case WM_DPICHANGED:
            {
                dpi_ = HIWORD(wParam);
                updateFonts();
                icons_.update(window_, *darkMode_, dpi_);
                const auto & bounds = *reinterpret_cast<const RECT *>(lParam);
                SetWindowPos(window_, nullptr, bounds.left, bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top,
                    SWP_NOZORDER | SWP_NOACTIVATE);
                layout();
                return TRUE;
            }
            case WM_THEMECHANGED:
            case WM_SETTINGCHANGE:
                icons_.update(window_, *darkMode_, dpi_);
                if (matrix_)
                    InvalidateRect(matrix_, nullptr, FALSE);
                if (channels_)
                    InvalidateRect(channels_, nullptr, FALSE);
                if (details_)
                    InvalidateRect(details_, nullptr, FALSE);
                return FALSE;
            }
            return FALSE;
        }

        INT_PTR onNotify(NMHDR & notice)
        {
            if (notice.idFrom == tabsId && notice.code == TCN_SELCHANGE)
            {
                showTab();
                return TRUE;
            }
            if (notice.idFrom != channelsId && notice.idFrom != detailsId)
                return FALSE;
            const bool channels = notice.idFrom == channelsId;
            if (notice.code == NM_CUSTOMDRAW)
            {
                const auto result = drawListValues(reinterpret_cast<const NMCUSTOMDRAW &>(notice), channels);
                SetWindowLongPtrW(window_, DWLP_MSGRESULT, result);
                return TRUE;
            }
            if (channels && notice.code == LVN_ITEMCHANGED)
            {
                const auto & change = reinterpret_cast<const NMLISTVIEW &>(notice);
                if ((change.uChanged & LVIF_STATE) && (change.uNewState & LVIS_SELECTED) &&
                    change.iItem >= 0 && static_cast<unsigned>(change.iItem) < oplChannelCount)
                {
                    selectedChannel_ = static_cast<unsigned>(change.iItem);
                    InvalidateRect(details_, nullptr, FALSE);
                }
            }
            if (notice.code == LVN_GETDISPINFOW)
            {
                auto & item = reinterpret_cast<NMLVDISPINFOW &>(notice).item;
                const auto row = static_cast<unsigned>(item.iItem);
                if ((item.mask & LVIF_TEXT) && row < (channels ? oplChannelCount : detailCount()))
                {
                    if (notice.hwndFrom == drawingList_ && item.iItem == drawingRow_ &&
                        (port_.open ? item.iSubItem == keyColumn : item.iSubItem > 0))
                        StringCchCopyW(item.pszText, item.cchTextMax, L"");
                    else
                    {
                        const auto column = channels ? channelText(row, item.iSubItem) : detailText(row, item.iSubItem);
                        StringCchCopyW(item.pszText, item.cchTextMax, column.c_str());
                    }
                }
            }
            else if (!channels && notice.code == LVN_GETINFOTIPW)
            {
                auto & item = reinterpret_cast<NMLVGETINFOTIPW &>(notice);
                const auto row = static_cast<unsigned>(item.iItem);
                if (row < detailCount())
                {
                    const auto state = detailText(row, 2);
                    StringCchCopyW(item.pszText, item.cchTextMax, state.c_str());
                }
            }
            return FALSE;
        }

        LRESULT drawListValues(const NMCUSTOMDRAW & draw, bool channels)
        {
            const bool connected = port_.open;
            if (draw.dwDrawStage == CDDS_PREPAINT)
            {
                drawingList_ = nullptr;
                if (connected && !channels)
                    return CDRF_DODEFAULT;
                const bool highContrast = highContrastEnabled();
                listValueColor_ = connected ? highlightColor(*darkMode_, highContrast) : inactiveValueColor(*darkMode_, highContrast);
                return CDRF_NOTIFYITEMDRAW;
            }
            const auto row = draw.dwItemSpec;
            if (draw.dwDrawStage == CDDS_ITEMPREPAINT && row < (channels ? oplChannelCount : detailCount()) &&
                (!connected || (channels && keyOn(registers_[channelRegisters(static_cast<unsigned>(row))[1]].value))))
            {
                // foobar2000's themed list supports item custom draw but may omit subitem notifications.
                drawingList_ = draw.hdr.hwndFrom;
                drawingRow_ = static_cast<int>(row);
                return CDRF_NOTIFYPOSTPAINT;
            }
            if (draw.dwDrawStage == CDDS_ITEMPOSTPAINT && draw.hdr.hwndFrom == drawingList_ &&
                row == static_cast<DWORD_PTR>(drawingRow_))
            {
                drawingList_ = nullptr;
                paintListValues(draw.hdc, draw.hdr.hwndFrom, drawingRow_, channels);
            }
            return CDRF_DODEFAULT;
        }

        void paintListValues(HDC dc, HWND list, int row, bool channels) const
        {
            const int saved = SaveDC(dc);
            const auto font = reinterpret_cast<HFONT>(SendMessageW(list, WM_GETFONT, 0, 0));
            if (font)
                SelectObject(dc, font);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, listValueColor_);
            const int lastColumn = port_.open ? keyColumn : channels ? 4 : 2;
            for (int column = keyColumn; column <= lastColumn; ++column)
            {
                RECT cell{};
                if (!ListView_GetSubItemRect(list, row, column, LVIR_BOUNDS, &cell))
                    continue;
                cell.left += scaled(5);
                const auto text = channels ? channelText(row, column) : detailText(row, column);
                DrawTextW(dc, text.c_str(), -1, &cell, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
            }
            RestoreDC(dc, saved);
        }

        std::wstring channelText(unsigned channel, int column) const
        {
            const auto addresses = channelRegisters(channel);
            const auto pitch = registers_[addresses[0]].value;
            const auto key = registers_[addresses[1]].value;
            const auto routing = registers_[addresses[2]].value;
            switch (column)
            {
            case 0: return std::to_wstring(channel + 1);
            case keyColumn: return key == MonitoredRegister::unknown ? unknownValue : keyOn(key) ? L"On" : L"Off";
            case 2: return key == MonitoredRegister::unknown ? unknownValue : std::to_wstring((key >> 2) & 7);
            case 3: return key == MonitoredRegister::unknown || pitch == MonitoredRegister::unknown ? unknownValue :
                std::to_wstring(((key & 3) << 8) | pitch);
            case 4:
            {
                if (routing == MonitoredRegister::unknown)
                    return unknownValue;
                std::wstring outputs;
                for (unsigned bit = 0; bit < 4; ++bit)
                    if (routing & (0x10 << bit))
                        outputs += {static_cast<wchar_t>(L'A' + bit), L' '};
                if (outputs.empty())
                    return L"None";
                outputs.pop_back();
                return outputs;
            }
            default: return {};
            }
        }

        std::wstring detailText(unsigned row, int column) const
        {
            const auto field = chipControls() ? chipFields[row] : NamedRegister{channelRegisters(selectedChannel_)[row], channelFields[row]};
            const auto value = registers_[field.address].value;
            if (column == 0)
                return std::format(L"{:03X}  {}", field.address, field.name);
            if (value == MonitoredRegister::unknown)
                return unknownValue;
            if (column == 1)
                return std::format(L"{:02X}", value);
            return describeCommand({field.address, static_cast<uint8_t>(value)});
        }

        bool showCommands() const { return TabCtrl_GetCurSel(tabs_) == 1; }
        bool chipControls() const { return SendMessageW(display_, CB_GETCURSEL, 0, 0) == 1; }
        unsigned detailCount() const { return chipControls() ? std::size(chipFields) : channelRegisterCount; }
        int scaled(int pixels) const { return MulDiv(pixels, dpi_, 96); }

        void showTab()
        {
            const bool show = showCommands();
            ShowWindow(matrix_, show ? SW_HIDE : SW_SHOWNA);
            for (const auto child : {GetDlgItem(window_, displayLabelId), display_, details_})
                ShowWindow(child, show ? SW_SHOWNA : SW_HIDE);
            ShowWindow(channels_, show && !chipControls() ? SW_SHOWNA : SW_HIDE);
            ListView_SetItemCount(details_, detailCount());
            InvalidateRect(details_, nullptr, FALSE);
            layout();
            refresh();
        }

        void refresh()
        {
            icons_.update(window_, *darkMode_, dpi_);
            const auto port = monitoredPort();
            const bool connectionChanged = port_.open != port.open;
            if (port_ != port)
            {
                port_ = port;
                SetDlgItemTextW(window_, statusId, describeMonitoredPort(port).c_str());
            }

            const auto registers = monitoredRegisters();
            const bool changed = connectionChanged || registers != registers_;
            registers_ = registers;
            if (showCommands())
            {
                if (changed)
                {
                    InvalidateRect(channels_, nullptr, FALSE);
                    InvalidateRect(details_, nullptr, FALSE);
                }
                return;
            }
            const auto now = GetTickCount64();
            if (changed || highlighted_)
                InvalidateRect(matrix_, nullptr, FALSE);
            highlighted_ = port.open && std::ranges::any_of(registers_, [&](const auto & reg) { return recentlyChanged(reg, now); });
        }

        HFONT createFont(const wchar_t * face, int points, BYTE pitch) const
        {
            return CreateFontW(-MulDiv(points, dpi_, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, pitch, face);
        }

        static BOOL CALLBACK setChildFont(HWND child, LPARAM font)
        {
            SendMessageW(child, WM_SETFONT, static_cast<WPARAM>(font), FALSE);
            return TRUE;
        }

        void updateFonts()
        {
            if (const auto font = createFont(L"Segoe UI", 9, DEFAULT_PITCH | FF_SWISS))
            {
                SendMessageW(window_, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
                EnumChildWindows(window_, setChildFont, reinterpret_cast<LPARAM>(font));
                DeleteObject(dialogFont_);
                dialogFont_ = font;
            }
            if (const auto font = createFont(L"Consolas", 10, FIXED_PITCH | FF_MODERN))
            {
                DeleteObject(matrixFont_);
                matrixFont_ = font;
            }
        }

        SIZE minimumWindowSize() const
        {
            RECT frame{}, client{};
            GetWindowRect(window_, &frame);
            GetClientRect(window_, &client);
            return {scaled(minimumClientAt96.cx) + frame.right - frame.left - client.right,
                scaled(minimumClientAt96.cy) + frame.bottom - frame.top - client.bottom};
        }

        void setMinimumSize(MINMAXINFO & limits) const
        {
            const auto size = minimumWindowSize();
            limits.ptMinTrackSize = {size.cx, size.cy};
        }

        void sizeInitialWindow() const
        {
            const auto size = minimumWindowSize();
            RECT frame{};
            GetWindowRect(window_, &frame);
            SetWindowPos(window_, nullptr, frame.left + (frame.right - frame.left - size.cx) / 2,
                frame.top + (frame.bottom - frame.top - size.cy) / 2, size.cx, size.cy, SWP_NOZORDER | SWP_NOACTIVATE);
        }

        void layout()
        {
            if (!tabs_)
                return;
            RECT client{};
            GetClientRect(window_, &client);
            const int margin = scaled(12), tabsTop = scaled(36);
            const int tabsWidth = std::max(0L, client.right - 2 * margin);
            const int tabsHeight = std::max(0L, client.bottom - tabsTop - margin);
            MoveWindow(GetDlgItem(window_, statusId), margin, scaled(9), tabsWidth, scaled(20), TRUE);
            MoveWindow(tabs_, margin, tabsTop, tabsWidth, tabsHeight, TRUE);

            RECT page{0, 0, tabsWidth, tabsHeight};
            TabCtrl_AdjustRect(tabs_, FALSE, &page);
            OffsetRect(&page, margin, tabsTop);
            InflateRect(&page, -scaled(8), -scaled(7));
            const int width = std::max(0L, page.right - page.left);
            const int height = std::max(0L, page.bottom - page.top);
            MoveWindow(matrix_, page.left, page.top, width, height, TRUE);

            MoveWindow(GetDlgItem(window_, displayLabelId), page.left, page.top, scaled(49), scaled(24), TRUE);
            MoveWindow(display_, page.left + scaled(54), page.top, scaled(152), scaled(76), TRUE);
            const auto listTop = page.top + scaled(35);
            const auto listHeight = std::max(0L, page.bottom - listTop);
            const auto channelWidth = scaled(320);
            const auto detailInset = chipControls() ? 0 : channelWidth + scaled(10);
            MoveWindow(channels_, page.left, listTop, channelWidth, listHeight, TRUE);
            MoveWindow(details_, page.left + detailInset, listTop, std::max(0, width - detailInset), listHeight, TRUE);
            setColumnWidths(channels_, {61, 52, 47, 69});
            setColumnWidths(details_, {178, 46});
        }

        void setColumnWidths(HWND list, std::initializer_list<int> fixedWidths) const
        {
            RECT bounds{};
            GetClientRect(list, &bounds);
            int remaining = bounds.right;
            int column = 0;
            for (const auto width : fixedWidths)
            {
                const auto pixels = scaled(width);
                ListView_SetColumnWidth(list, column++, pixels);
                remaining -= pixels;
            }
            ListView_SetColumnWidth(list, column, std::max(scaled(48), remaining));
        }

        INT_PTR paintMatrix(const DRAWITEMSTRUCT & item) const
        {
            const auto width = item.rcItem.right - item.rcItem.left;
            const auto height = item.rcItem.bottom - item.rcItem.top;
            if (width <= 0 || height <= 0)
                return TRUE;

            const auto memory = CreateCompatibleDC(item.hDC);
            const auto bitmap = memory ? CreateCompatibleBitmap(item.hDC, width, height) : nullptr;
            if (bitmap)
            {
                const auto previous = SelectObject(memory, bitmap);
                drawMatrix(memory, {0, 0, width, height});
                BitBlt(item.hDC, item.rcItem.left, item.rcItem.top, width, height, memory, 0, 0, SRCCOPY);
                SelectObject(memory, previous);
                DeleteObject(bitmap);
            }
            else
            {
                drawMatrix(item.hDC, item.rcItem);
            }
            if (memory)
                DeleteDC(memory);
            return TRUE;
        }

        void drawMatrix(HDC dc, RECT bounds) const
        {
            const int saved = SaveDC(dc);
            const bool highContrast = highContrastEnabled();
            const bool dark = *darkMode_ && !highContrast;
            const auto foreground = dark ? RGB(232, 232, 232) : GetSysColor(COLOR_WINDOWTEXT);
            const bool connected = port_.open;
            const auto valueColor = connected ? foreground : inactiveValueColor(dark, highContrast);
            const auto highlight = highlightColor(dark, highContrast);
            const auto brush = dark ? CreateSolidBrush(RGB(30, 30, 30)) : GetSysColorBrush(COLOR_WINDOW);
            FillRect(dc, &bounds, brush);
            if (dark)
                DeleteObject(brush);
            SetBkMode(dc, TRANSPARENT);

            SelectObject(dc, matrixFont_ ? matrixFont_ : GetStockObject(SYSTEM_FIXED_FONT));
            TEXTMETRICW metrics{};
            GetTextMetricsW(dc, &metrics);
            const int cell = metrics.tmAveCharWidth;
            const int line = metrics.tmHeight + scaled(1);
            const int inset = scaled(10);
            const int bankWidth = 52 * cell;
            const int gap = scaled(22);
            const int width = bounds.right - bounds.left;
            const int top = bounds.top + inset;
            const auto now = GetTickCount64();
            const auto headingFont = dialogFont_ ? dialogFont_ : reinterpret_cast<HFONT>(SendMessageW(window_, WM_GETFONT, 0, 0));

            for (unsigned bank = 0; bank < 2; ++bank)
            {
                const int x = bounds.left + std::max(inset, (width - 2 * bankWidth - gap) / 2) + bank * (bankWidth + gap);
                SetTextColor(dc, foreground);
                const auto fixed = headingFont ? SelectObject(dc, headingFont) : nullptr;
                const wchar_t * title = bank ? L"Bank 1 \u00b7 OPL3 Port 1" : L"Bank 0 \u00b7 OPL3 Port 0";
                TextOutW(dc, x, top, title, lstrlenW(title));
                if (fixed)
                    SelectObject(dc, fixed);

                const int gridTop = top + line + scaled(6);
                std::array<wchar_t, 52> header;
                header.fill(L' ');
                for (unsigned column = 0; column < 16; ++column)
                    writeHex(header.data() + 5 + column * 3, column, 1);
                TextOutW(dc, x, gridTop, header.data(), static_cast<int>(header.size()));
                for (unsigned row = 0; row < 16; ++row)
                {
                    std::array<wchar_t, 52> bytes;
                    bytes.fill(L' ');
                    writeHex(bytes.data(), bank * 0x100 + row * 16, 3);
                    const int y = gridTop + (row + 1) * line;
                    for (unsigned column = 0; column < 16; ++column)
                    {
                        const auto & reg = registers_[bank * 0x100 + row * 16 + column];
                        const auto index = 5 + column * 3;
                        if (reg.value == MonitoredRegister::unknown)
                            bytes[index] = bytes[index + 1] = L'-';
                        else if (!connected || !recentlyChanged(reg, now))
                            writeHex(bytes.data() + index, reg.value, 2);
                    }
                    SetTextColor(dc, foreground);
                    TextOutW(dc, x, y, bytes.data(), 3);
                    SetTextColor(dc, valueColor);
                    TextOutW(dc, x + 5 * cell, y, bytes.data() + 5, static_cast<int>(bytes.size()) - 5);
                    if (!connected)
                        continue;
                    SetTextColor(dc, highlight);
                    for (unsigned column = 0; column < 16; ++column)
                    {
                        const auto & reg = registers_[bank * 0x100 + row * 16 + column];
                        if (!recentlyChanged(reg, now))
                            continue;
                        wchar_t value[2];
                        writeHex(value, reg.value, 2);
                        TextOutW(dc, x + (5 + column * 3) * cell, y, value, 2);
                    }
                }
            }
            RestoreDC(dc, saved);
        }

        HWND window_ = nullptr;
        HWND tabs_ = nullptr;
        HWND matrix_ = nullptr;
        HWND display_ = nullptr;
        HWND channels_ = nullptr;
        HWND details_ = nullptr;
        HFONT dialogFont_ = nullptr;
        HFONT matrixFont_ = nullptr;
        OplWindowIcons icons_;
        COLORREF listValueColor_ = 0;
        HWND drawingList_ = nullptr;
        int drawingRow_ = -1;
        UINT dpi_ = 96;
        MonitoredPort port_{};
        unsigned selectedChannel_ = 0;
        bool highlighted_ = false;
        std::array<MonitoredRegister, 0x200> registers_{};
        std::unique_ptr<fb2k::CCoreDarkModeHooks> darkMode_;
    };

    std::unique_ptr<MonitorWindow> monitor;

    class MonitorMenu : public mainmenu_commands
    {
    public:
        t_uint32 get_command_count() override { return 1; }
        GUID get_command(t_uint32) override { return {0xa21415ab, 0x46ed, 0x4db1, {0x84, 0x1f, 0x93, 0x2a, 0x8e, 0xb1, 0x8a, 0x2b}}; }
        GUID get_parent() override { return mainmenu_groups::view; }
        void get_name(t_uint32, pfc::string_base & out) override { out = "RetroWave OPL3 Monitor"; }
        bool get_description(t_uint32, pfc::string_base & out) override
        {
            out = "Show the RetroWave's live OPL3 register matrix and channel state.";
            return true;
        }
        void execute(t_uint32, ctx_t) override
        {
            if (!monitor)
                monitor = std::make_unique<MonitorWindow>();
            monitor->show();
        }
    };

    mainmenu_commands_factory_t<MonitorMenu> monitorMenu;
    FB2K_RUN_ON_QUIT([] { monitor.reset(); });
}

HWND createRetroWaveDialog(int resource, DLGPROC procedure, LPARAM context)
{
    // foobar2000 is system-DPI aware. Give this top-level window its own per-monitor context.
    static const auto setDpiContext = user32Function<DPI_AWARENESS_CONTEXT (WINAPI *)(DPI_AWARENESS_CONTEXT)>(
        "SetThreadDpiAwarenessContext");
    const auto previous = setDpiContext ? setDpiContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) : nullptr;
    const auto dialog = CreateDialogParamW(core_api::get_my_instance(), MAKEINTRESOURCEW(resource),
        core_api::get_main_window(), procedure, context);
    if (previous)
        setDpiContext(previous);
    return dialog;
}

UINT retroWaveWindowDpi(HWND window)
{
    static const auto getDpi = user32Function<UINT (WINAPI *)(HWND)>("GetDpiForWindow");
    if (getDpi)
        return getDpi(window);
    const auto dc = GetDC(window);
    const auto dpi = GetDeviceCaps(dc, LOGPIXELSX);
    ReleaseDC(window, dc);
    return dpi > 0 ? dpi : 96;
}

void OplWindowIcons::update(HWND window, bool dark, UINT dpi)
{
    if (!dpi)
        dpi = retroWaveWindowDpi(window);
    if (dpi_ == dpi && dark_ == dark)
        return;

    dpi_ = dpi;
    dark_ = dark;
    const auto resource = MAKEINTRESOURCEW(dark ? IDI_MONITOR_DARK : IDI_MONITOR_LIGHT);
    static const auto getMetric = user32Function<int (WINAPI *)(int, UINT)>("GetSystemMetricsForDpi");
    const auto setIcon = [&](WPARAM type, HICON & current, int xMetric, int yMetric, int fallback) {
        const int width = getMetric ? getMetric(xMetric, dpi) : MulDiv(fallback, dpi, 96);
        const int height = getMetric ? getMetric(yMetric, dpi) : MulDiv(fallback, dpi, 96);
        const auto icon = static_cast<HICON>(LoadImageW(core_api::get_my_instance(), resource, IMAGE_ICON, width, height, LR_DEFAULTCOLOR));
        if (icon)
        {
            SendMessageW(window, WM_SETICON, type, reinterpret_cast<LPARAM>(icon));
            if (current)
                DestroyIcon(current);
            current = icon;
        }
    };
    setIcon(ICON_SMALL, small_, SM_CXSMICON, SM_CYSMICON, 16);
    setIcon(ICON_BIG, large_, SM_CXICON, SM_CYICON, 32);
}

void OplWindowIcons::clear(HWND window)
{
    const auto clearIcon = [&](WPARAM type, HICON & icon) {
        if (icon)
        {
            SendMessageW(window, WM_SETICON, type, 0);
            DestroyIcon(icon);
            icon = nullptr;
        }
    };
    clearIcon(ICON_SMALL, small_);
    clearIcon(ICON_BIG, large_);
    dpi_ = 0;
}
