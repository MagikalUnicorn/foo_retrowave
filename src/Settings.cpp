#include <sdk/foobar2000-lite.h>
#include <sdk/cfg_var.h>
#include <sdk/core_api.h>
#include <sdk/coreDarkMode.h>
#include <sdk/popup_message.h>
#include <sdk/preferences_page.h>

#include "Board.h"
#include "Credits.h"
#include "Opl.h"
#include "Playback.h"
#include "Settings.h"

#include <algorithm>
#include <ranges>

namespace
{
    constexpr int portControl = 101;
    constexpr int refreshControl = 103;
    constexpr int creditsControl = 104;
    constexpr int portStatusControl = 105;
    constexpr int portLabelControl = 106;
    constexpr int seekFadeControl = 107;
    constexpr int seekFadeLabelControl = 108;
    constexpr int resetBoardControl = 109;
    constexpr unsigned seekFadeChoices[] = {0, 50, 100};
    constexpr unsigned defaultSeekFade = 50;
    constexpr GUID pageGuid{0xf16c237b, 0xbaed, 0x4ddd, {0x8b, 0x37, 0x22, 0x81, 0xa5, 0xea, 0x43, 0x6c}};
    cfg_var_modern::cfg_int portSetting({0x2c3b4817, 0xb361, 0x4f4b, {0xb4, 0xcc, 0xf8, 0x37, 0x11, 0x6b, 0xc3, 0xc1}}, 0);
    cfg_var_modern::cfg_int seekFadeSetting({0x41112602, 0xf79a, 0x4e85, {0xbe, 0xc8, 0x73, 0x1b, 0x4e, 0xdc, 0x67, 0xe1}}, defaultSeekFade);
    cfg_var_modern::cfg_string disabledExtensions({0xc9288e41, 0x725c, 0x4605, {0x84, 0x74, 0x7d, 0x10, 0x0f, 0xd7, 0x21, 0xb5}}, "");

    const std::vector<std::string_view> & supportedExtensions()
    {
        static const auto extensions = [] {
            static const std::string names = "vgm;vgz;imf;wlf;adlib;opb;s98;" + trackerExtensions();
            std::vector<std::string_view> list;
            for (const auto part : std::string_view(names) | std::views::split(';'))
                list.emplace_back(part.begin(), part.end());
            std::ranges::sort(list);
            return list;
        }();
        return extensions;
    }

    bool containsExtension(std::string_view names, std::string_view extension)
    {
        for (const auto part : names | std::views::split(';'))
            if (std::ranges::equal(part, extension))
                return true;
        return false;
    }

    void appendExtension(std::string & names, std::string_view extension)
    {
        if (!names.empty())
            names += ';';
        names += extension;
    }

    class SettingsWindow : public preferences_page_instance
    {
    public:
        SettingsWindow(HWND parent, preferences_page_callback::ptr callback) : callback_(callback)
        {
            window_ = CreateDialogParamW(core_api::get_my_instance(), MAKEINTRESOURCEW(100), parent,
                dialogProcedure, reinterpret_cast<LPARAM>(this));
            if (!window_)
                throw std::runtime_error("Could not create RetroWave settings");
        }

        HWND get_wnd() override { return window_; }

        t_uint32 get_state() override
        {
            const bool changed = port() != selectedPort() || seekFade() != seekFadeMilliseconds();
            return preferences_state::resettable | preferences_state::dark_mode_supported |
                (changed ? preferences_state::changed : 0);
        }

        void apply() override
        {
            portSetting = port();
            seekFadeSetting = seekFade();
            callback_->on_state_changed();
        }

        void reset() override
        {
            loadPorts(0);
            const auto index = std::ranges::find(seekFadeChoices, defaultSeekFade) - std::begin(seekFadeChoices);
            SendDlgItemMessageW(window_, seekFadeControl, CB_SETCURSEL, index, 0);
            callback_->on_state_changed();
        }

    private:
        unsigned port() const
        {
            const auto index = SendDlgItemMessageW(window_, portControl, CB_GETCURSEL, 0, 0);
            if (index < 1)
                return 0;
            return (unsigned) SendDlgItemMessageW(window_, portControl, CB_GETITEMDATA, index, 0);
        }

        void loadPorts(unsigned selection)
        {
            SendDlgItemMessageW(window_, portControl, CB_RESETCONTENT, 0, 0);
            SendDlgItemMessageW(window_, portControl, CB_ADDSTRING, 0, (LPARAM) L"Select a port");

            auto ports = serialPorts();
            noPorts_ = ports.empty();
            const bool unavailable = selection && std::ranges::find(ports, selection) == ports.end();
            if (unavailable)
                ports.push_back(selection);

            int selectedIndex = 0;
            for (const unsigned number : ports)
            {
                std::wstring text = L"COM" + std::to_wstring(number);
                if (unavailable && number == selection)
                    text += L" (unavailable)";
                const auto index = SendDlgItemMessageW(window_, portControl, CB_ADDSTRING, 0, (LPARAM) text.c_str());
                if (index < 0)
                    continue;

                SendDlgItemMessageW(window_, portControl, CB_SETITEMDATA, index, number);
                if (number == selection)
                    selectedIndex = (int) index;
            }
            SendDlgItemMessageW(window_, portControl, CB_SETCURSEL, selectedIndex, 0);
            showPortDetails();
        }

        void showPortDetails()
        {
            const auto selection = port();
            const auto details = serialPortDetails(selection);
            SetDlgItemTextW(window_, portStatusControl, noPorts_
                ? L"No COM ports detected. Connect the RetroWave and click Refresh." : details.c_str());
            EnableWindow(GetDlgItem(window_, resetBoardControl), selection != 0);
        }

        unsigned seekFade() const
        {
            const auto index = SendDlgItemMessageW(window_, seekFadeControl, CB_GETCURSEL, 0, 0);
            return index >= 0 && index < std::ssize(seekFadeChoices) ? seekFadeChoices[index] : defaultSeekFade;
        }

        void loadSeekFade()
        {
            const auto saved = seekFadeMilliseconds();
            for (const auto value : seekFadeChoices)
            {
                const auto label = value == 0 ? L"Off" : std::to_wstring(value) + L" ms";
                const auto index = SendDlgItemMessageW(window_, seekFadeControl, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
                if (value == saved && index >= 0)
                    SendDlgItemMessageW(window_, seekFadeControl, CB_SETCURSEL, index, 0);
            }
        }

        void alignRow(int dropdown, std::initializer_list<int> controls)
        {
            RECT bounds{};
            GetWindowRect(GetDlgItem(window_, dropdown), &bounds);
            const auto height = bounds.bottom - bounds.top;
            for (const int id : controls)
            {
                const auto control = GetDlgItem(window_, id);
                GetWindowRect(control, &bounds);
                SetWindowPos(control, nullptr, 0, 0, bounds.right - bounds.left, height,
                    SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            }
        }

        static INT_PTR CALLBACK dialogProcedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
        {
            if (message == WM_INITDIALOG)
            {
                const auto self = reinterpret_cast<SettingsWindow *>(lparam);
                SetWindowLongPtrW(window, DWLP_USER, lparam);
                self->window_ = window;
                self->darkMode_.AddDialogWithControls(window);
                self->loadPorts(selectedPort());
                self->loadSeekFade();
                self->alignRow(portControl, {portLabelControl, refreshControl});
                self->alignRow(seekFadeControl, {seekFadeLabelControl});
                return TRUE;
            }

            const auto self = reinterpret_cast<SettingsWindow *>(GetWindowLongPtrW(window, DWLP_USER));
            if (!self)
                return FALSE;

            if (message == WM_NCDESTROY)
                self->window_ = nullptr;
            if (message == WM_COMMAND)
            {
                const int control = LOWORD(wparam);
                if (control == refreshControl && HIWORD(wparam) == BN_CLICKED)
                {
                    self->loadPorts(self->port());
                    return TRUE;
                }
                if (control == resetBoardControl && HIWORD(wparam) == BN_CLICKED)
                {
                    if (const auto port = self->port())
                        resetBoard(port);
                    return TRUE;
                }
                if (control == creditsControl && HIWORD(wparam) == BN_CLICKED)
                {
                    popup_message_v3::query_t credits;
                    credits.title = "RetroWave OPL3 Express - Credits and licenses";
                    credits.msg = componentCredits;
                    credits.buttons = popup_message_v3::buttonOK;
                    credits.wndParent = window;
                    credits.show();
                    return TRUE;
                }
                if ((control == portControl || control == seekFadeControl) && HIWORD(wparam) == CBN_SELCHANGE)
                {
                    if (control == portControl)
                        self->showPortDetails();
                    self->callback_->on_state_changed();
                    return TRUE;
                }
            }
            return FALSE;
        }

        HWND window_ = nullptr;
        preferences_page_callback::ptr callback_;
        fb2k::CCoreDarkModeHooks darkMode_;
        bool noPorts_ = false;
    };

    class SettingsPage : public preferences_page_v3
    {
    public:
        const char * get_name() override { return "RetroWave OPL3 Express"; }
        GUID get_guid() override { return pageGuid; }
        GUID get_parent_guid() override { return guid_input; }

        preferences_page_instance::ptr instantiate(HWND parent, preferences_page_callback::ptr callback) override
        {
            return fb2k::service_new<SettingsWindow>(parent, callback);
        }
    };

    preferences_page_factory_t<SettingsPage> settingsFactory;

    constexpr int fileTypesLabel = 111;
    constexpr int enableAll = 112;
    constexpr int disableAll = 113;
    constexpr int firstExtensionControl = 200;

    class FileTypesWindow : public preferences_page_instance
    {
    public:
        FileTypesWindow(HWND parent, preferences_page_callback::ptr callback) : callback_(callback)
        {
            window_ = CreateDialogParamW(core_api::get_my_instance(), MAKEINTRESOURCEW(110), parent,
                dialogProcedure, reinterpret_cast<LPARAM>(this));
            if (!window_ || checkboxes_.size() != supportedExtensions().size())
            {
                if (window_)
                    DestroyWindow(window_);
                throw std::runtime_error("Could not create RetroWave file type settings");
            }
        }

        HWND get_wnd() override { return window_; }

        t_uint32 get_state() override
        {
            const auto saved = disabledExtensions.get();
            const bool changed = uncheckedExtensions() != saved.c_str();
            return preferences_state::resettable | preferences_state::dark_mode_supported |
                (changed ? preferences_state::changed : 0);
        }

        void apply() override
        {
            disabledExtensions = uncheckedExtensions().c_str();
            callback_->on_state_changed();
        }

        void reset() override { setAll(true); }

    private:
        void createCheckboxes(HWND window)
        {
            const auto saved = disabledExtensions.get();
            const auto & extensions = supportedExtensions();
            const int rows = (static_cast<int>(extensions.size()) + 3) / 4;
            const auto font = SendMessageW(window, WM_GETFONT, 0, 0);
            auto previous = GetDlgItem(window, fileTypesLabel);
            checkboxes_.reserve(extensions.size());

            for (int index = 0; index < static_cast<int>(extensions.size()); ++index)
            {
                const auto extension = extensions[index];
                const auto label = L"." + std::wstring(extension.begin(), extension.end());
                const int x = 7 + 79 * (index / rows);
                const int y = 22 + 14 * (index % rows);
                RECT bounds{x, y, x + 72, y + 14};
                MapDialogRect(window, &bounds);
                const auto checkbox = CreateWindowExW(0, L"Button", label.c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                    bounds.left, bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top, window,
                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(firstExtensionControl + index)), core_api::get_my_instance(), nullptr);
                if (!checkbox)
                    return;
                SetWindowPos(checkbox, previous, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                SendMessageW(checkbox, WM_SETFONT, font, FALSE);
                SendMessageW(checkbox, BM_SETCHECK, containsExtension(saved.c_str(), extension) ? BST_UNCHECKED : BST_CHECKED, 0);
                checkboxes_.push_back(checkbox);
                previous = checkbox;
            }
        }

        std::string uncheckedExtensions() const
        {
            std::string unchecked;
            const auto & extensions = supportedExtensions();
            for (size_t index = 0; index < checkboxes_.size(); ++index)
                if (SendMessageW(checkboxes_[index], BM_GETCHECK, 0, 0) != BST_CHECKED)
                    appendExtension(unchecked, extensions[index]);
            return unchecked;
        }

        void setAll(bool checked)
        {
            for (const auto checkbox : checkboxes_)
                SendMessageW(checkbox, BM_SETCHECK, checked ? BST_CHECKED : BST_UNCHECKED, 0);
            callback_->on_state_changed();
        }

        static INT_PTR CALLBACK dialogProcedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
        {
            if (message == WM_INITDIALOG)
            {
                const auto self = reinterpret_cast<FileTypesWindow *>(lparam);
                SetWindowLongPtrW(window, DWLP_USER, lparam);
                self->createCheckboxes(window);
                self->darkMode_.AddDialogWithControls(window);
                return TRUE;
            }

            const auto self = reinterpret_cast<FileTypesWindow *>(GetWindowLongPtrW(window, DWLP_USER));
            if (!self)
                return FALSE;

            if (message == WM_COMMAND && HIWORD(wparam) == BN_CLICKED)
            {
                const int control = LOWORD(wparam);
                if (control == enableAll || control == disableAll)
                {
                    self->setAll(control == enableAll);
                    return TRUE;
                }
                if (control >= firstExtensionControl && control - firstExtensionControl < static_cast<int>(self->checkboxes_.size()))
                {
                    self->callback_->on_state_changed();
                    return TRUE;
                }
            }
            return FALSE;
        }

        HWND window_ = nullptr;
        std::vector<HWND> checkboxes_;
        preferences_page_callback::ptr callback_;
        fb2k::CCoreDarkModeHooks darkMode_;
    };

    class FileTypesPage : public preferences_page_v3
    {
    public:
        const char * get_name() override { return "File Types"; }
        GUID get_guid() override { return {0x3b01fcc8, 0x0092, 0x4e34, {0x88, 0x8e, 0xe7, 0x77, 0x5b, 0x84, 0x1d, 0x9f}}; }
        GUID get_parent_guid() override { return pageGuid; }

        preferences_page_instance::ptr instantiate(HWND parent, preferences_page_callback::ptr callback) override
        {
            return fb2k::service_new<FileTypesWindow>(parent, callback);
        }
    };

    preferences_page_factory_t<FileTypesPage> fileTypesFactory;
}

unsigned selectedPort()
{
    return (unsigned) std::clamp<int64_t>(portSetting.get(), 0, 65535);
}

unsigned seekFadeMilliseconds()
{
    const auto value = seekFadeSetting.get();
    return std::ranges::find(seekFadeChoices, value) != std::end(seekFadeChoices) ? static_cast<unsigned>(value) : defaultSeekFade;
}

bool isExtensionEnabled(std::string_view extension)
{
    const auto & supported = supportedExtensions();
    const auto match = std::ranges::find_if(supported, [&](std::string_view name) {
        return pfc::stricmp_ascii_ex(name.data(), name.size(), extension.data(), extension.size()) == 0;
    });
    if (match == supported.end())
        return false;

    const auto disabled = disabledExtensions.get();
    return !containsExtension(disabled.c_str(), *match);
}

std::string enabledExtensions()
{
    const auto disabled = disabledExtensions.get();
    std::string enabled;
    for (const auto extension : supportedExtensions())
        if (!containsExtension(disabled.c_str(), extension))
            appendExtension(enabled, extension);
    return enabled;
}
