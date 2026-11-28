#include <sdk/foobar2000-lite.h>
#include <sdk/abort_callback_impl.h>
#include <sdk/console.h>
#include <sdk/coreDarkMode.h>
#include <sdk/initquit.h>
#include <sdk/modeless_dialog.h>
#include <sdk/playback_control.h>
#include <sdk/play_callback.h>
#include <sdk/popup_message.h>
#include <sdk/threadsLite.h>
#include <pfc/string-conv-lite.h>

#include "Playback.h"
#include "Board.h"
#include "MonitorResources.h"
#include "Settings.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

namespace
{
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;
    constexpr auto deClick = 6ms;
    constexpr auto fadeStep = 2ms;
    constexpr auto keyRelease = 4ms;
    constexpr auto reconnectInterval = 1s;

    enum class Recovery { none, reconnect, fallback };

    struct Selection
    {
        std::shared_ptr<const Song> song;
        unsigned port;
    };

    struct PlaybackFailure
    {
        std::string path;
        std::string message;
    };

    struct PlaybackClock
    {
        std::shared_ptr<const Selection> selection;
        Clock::time_point anchor{};
        double seconds = 0;
        uint64_t seeks = 0;
        std::chrono::milliseconds seekFade{};
        bool paused = false;
        bool muted = false;
        Recovery recovery = Recovery::none;

        double positionAt(Clock::time_point now) const
        {
            return paused ? seconds : seconds + std::chrono::duration<double>(now - anchor).count();
        }

        Clock::time_point deadlineAt(double position) const
        {
            return anchor + std::chrono::ceil<Clock::duration>(std::chrono::duration<double>(position - seconds));
        }
    };

    void waitForPlaybackWake(win32_event & wake, HANDLE timer, std::optional<Clock::time_point> deadline)
    {
        if (!deadline)
        {
            wake.wait();
            return;
        }

        const auto remaining = *deadline - Clock::now();
        if (remaining <= Clock::duration::zero())
        {
            wake.wait_for(0.);
            return;
        }

        using TimerTicks = std::chrono::duration<int64_t, std::ratio<1, 10'000'000>>;
        LARGE_INTEGER due{};
        due.QuadPart = -std::chrono::ceil<TimerTicks>(remaining).count();
        if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE))
        {
            win32_event::g_twoEventWait(wake.get_handle(), timer, -1.);
            return;
        }

        wake.wait_for(std::chrono::ceil<std::chrono::milliseconds>(remaining).count() / 1000.);
    }

    unsigned oplAttenuation(double gain)
    {
        if (gain == 1.)
            return 0;
        if (gain == 0.)
            return 63;
        // Each YMF262 total-level step attenuates the operator by 0.75 dB.
        return static_cast<unsigned>(std::min(63l, std::lround(-20. * std::log10(gain) / 0.75)));
    }

    void showHardwareError(const char * message)
    {
        console::printf("RetroWave OPL3 Express: %s", message);
        popup_message_v3::query_t popup;
        popup.title = "RetroWave OPL3 Express";
        popup.msg = message;
        popup.buttons = popup_message_v3::buttonOK;
        popup.icon = popup_message_v3::iconError;
        popup.show();
    }

    class HardwarePlayback
    {
    public:
        HardwarePlayback(const Song & song, unsigned port, bool resetOnOpen)
            : board_(port, resetOnOpen), opl_(song.opl), end_(song.opl.frames / double(OplSong::rate))
        {
            if (!resetOnOpen)
                clearChip(true);
            console::printf("RetroWave OPL3 Express opened COM%u", port);
        }

        void stop() { clearChip(false); }
        bool hasRestored(uint64_t seek) const { return seeks_ == seek; }

        void resetOnShutdown()
        {
            setGain(0., true);
            board_.flush();
            board_.reset();
        }

        std::optional<Clock::time_point> update(const PlaybackClock & clock)
        {
            const auto now = Clock::now();
            const double position = clock.positionAt(now);
            if (position >= end_ && clock.recovery != Recovery::reconnect)
                return std::nullopt;

            if (now >= nextPortCheck_)
            {
                board_.checkConnection();
                nextPortCheck_ = now + 1s;
            }

            const bool seeked = clock.seeks != seeks_;
            const auto sample = oplSample(position);
            const auto next = opl_.nextSample();
            const bool missedWrites = !clock.paused && next && sample > *next && sample - *next > OplSong::rate / 3;
            const bool restore = seeked || missedWrites || fadeOutStarted_ || releaseUntil_;
            if (restore)
            {
                if (!releaseUntil_)
                {
                    if (!outputMuted_ && !clock.paused && !clock.muted)
                    {
                        if (!fadeOutStarted_)
                        {
                            fadeOutStarted_ = now;
                            fadeOutGain_ = gain_;
                        }
                        if (now - *fadeOutStarted_ < deClick)
                        {
                            const auto progress = std::chrono::duration<double>(now - *fadeOutStarted_) / deClick;
                            setGain(fadeOutGain_ * (1. - progress), false);
                            board_.flush();
                            return std::min(now + fadeStep, *fadeOutStarted_ + deClick);
                        }
                    }

                    muteAndRelease();
                    releaseUntil_ = Clock::now() + keyRelease;
                }
                if (now < *releaseUntil_)
                    return releaseUntil_;

                releaseUntil_.reset();
                fadeOutStarted_.reset();
                fadeDuration_ = seeked ? std::max(deClick, clock.seekFade) : deClick;
                fadeElapsed_ = {};
                lastFadeTick_.reset();
                seeks_ = clock.seeks;
            }

            setGain(fadeGain(now, clock.paused), clock.paused || clock.muted);
            if (restore)
                write(opl_.seek(sample, registers_));
            else if (!clock.paused)
                write(opl_.through(sample));
            board_.flush();

            if (clock.paused)
                return nextPortCheck_;

            const auto sentAt = Clock::now();
            if (restore)
                lastFadeTick_ = sentAt;

            auto deadline = std::min(nextPortCheck_, clock.deadlineAt(end_));
            if (const auto nextSample = opl_.nextSample())
                deadline = std::min(deadline, clock.deadlineAt(*nextSample / double(OplSong::rate)));
            if (fadeDuration_.count())
                deadline = std::min(deadline, sentAt + fadeStep);
            return deadline;
        }

    private:
        void setGain(double gain, bool muted)
        {
            gain_ = gain;
            outputMuted_ = muted || gain == 0.;
            board_.setAttenuation(oplAttenuation(gain));
            board_.setMuted(outputMuted_);
        }

        double fadeGain(Clock::time_point now, bool paused)
        {
            if (fadeDuration_.count() == 0)
                return 1.;

            if (paused)
                lastFadeTick_.reset();
            else
            {
                if (lastFadeTick_)
                    fadeElapsed_ += now - *lastFadeTick_;
                lastFadeTick_ = now;
            }

            if (fadeElapsed_ >= fadeDuration_)
            {
                fadeDuration_ = {};
                return 1.;
            }
            return std::chrono::duration<double>(fadeElapsed_) / fadeDuration_;
        }

        void write(std::span<const OplWrite> writes)
        {
            for (const auto & entry : writes)
                writeRegister(entry.address, entry.value);
        }

        void writeRegister(uint16_t address, uint8_t value)
        {
            registers_[address] = value;
            board_.writeRegister(address, value);
        }

        void muteAndRelease()
        {
            setGain(0., true);
            releaseVoices();
            board_.flush();
        }

        void clearChip(bool opened)
        {
            muteAndRelease();
            std::this_thread::sleep_for(keyRelease);

            if (opened)
            {
                // The port was released between tracks, so another client may have programmed the chip.
                for (const uint16_t address : {0x01, 0x02, 0x03, 0x04, 0x08, 0x104})
                    writeRegister(address, 0);
                for (const uint16_t bank : {0, 0x100})
                {
                    for (const uint16_t base : {0x20, 0x40, 0x60, 0x80, 0xe0})
                        for (uint16_t offset = 0; offset < 0x16; ++offset)
                            if (offset % 8 < 6)
                                writeRegister(bank + base + offset, 0);
                    for (uint16_t channel = 0; channel < 9; ++channel)
                        writeRegister(bank + 0xa0 + channel, 0);
                }
            }
            else
            {
                for (uint16_t address = 0; address < registers_.size(); ++address)
                    if (registers_[address] != 0)
                        writeRegister(address, 0);
            }

            setGain(1., false);
            board_.flush();
        }

        void releaseVoices()
        {
            // Use the fastest release before switching off the melodic and percussion keys.
            // Keep the temporary values in the register image so they get restored even if the song never wrote them.
            for (const uint16_t bank : {0, 0x100})
            {
                for (const uint16_t group : {0x80, 0x88, 0x90})
                    for (uint16_t offset = 0; offset < 6; ++offset)
                    {
                        const uint16_t address = bank + group + offset;
                        if ((registers_[address] & 0x0f) != 0x0f)
                            writeRegister(address, registers_[address] | 0x0f);
                    }
                for (uint16_t channel = 0; channel < 9; ++channel)
                {
                    const uint16_t address = bank + 0xb0 + channel;
                    writeRegister(address, registers_[address] & 0xdf);
                }
            }
            writeRegister(0xbd, registers_[0xbd] & 0xe0);
        }

        Board board_;
        OplCursor opl_;
        const double end_;
        OplRegisters registers_{};
        Clock::time_point nextPortCheck_{};
        std::chrono::milliseconds fadeDuration_{};
        Clock::duration fadeElapsed_{};
        std::optional<Clock::time_point> lastFadeTick_;
        std::optional<Clock::time_point> fadeOutStarted_;
        std::optional<Clock::time_point> releaseUntil_;
        double fadeOutGain_ = 1.;
        double gain_ = 1.;
        bool outputMuted_ = true;
        uint64_t seeks_ = 0;
    };

    class Playback : public play_callback_static
    {
    public:
        Playback() { wake_.create(false, false); }

        void requestReset(unsigned port)
        {
            if (quitting_)
                return;
            if (state_.selection)
            {
                const auto selection = state_.selection;
                playback_control::get()->stop();
                if (state_.selection == selection)
                    on_playback_stop(play_control::stop_reason_user);
            }
            startWorker();
            {
                std::lock_guard lock(mutex_);
                requestedReset_ = port;
            }
            wake_.set_state(true);
        }

        void prepare(std::shared_ptr<const Selection> selection)
        {
            if (quitting_ || (restartFailure_ && restartFailure_->path == selection->song->path))
                return;

            std::erase_if(pending_, [&](const auto & previous) { return previous->song->path == selection->song->path; });
            pending_.push_back(std::move(selection));
            if (!state_.selection)
                state_.muted = playback_control::get()->is_muted();
            activate();
        }

        std::string serialFailure(std::string_view path)
        {
            std::lock_guard lock(mutex_);
            if (restartFailure_ && restartFailure_->path == path)
                return restartFailure_->message;
            return {};
        }

        unsigned get_flags() override
        {
            return flag_on_playback_starting | flag_on_playback_new_track | flag_on_playback_stop |
                flag_on_playback_seek | flag_on_playback_pause | flag_on_volume_change;
        }

        void on_playback_new_track(metadb_handle_ptr track) override
        {
            clearSerialFailure();
            clearActive();
            path_ = track->get_path();
            activate();
        }

        void on_playback_stop(play_control::t_stop_reason reason) override
        {
            clearSerialFailure();
            clearActive();
            path_.clear();
            if (reason != play_control::stop_reason_starting_another)
                pending_.clear();
        }

        void on_playback_seek(double seconds) override
        {
            state_.anchor = Clock::now();
            state_.seconds = std::max(0., seconds);
            ++state_.seeks;
            state_.seekFade = std::chrono::milliseconds(seekFadeMilliseconds());
            if (state_.selection)
                publish();
        }

        void on_playback_starting(play_control::t_track_command, bool paused) override
        {
            clearSerialFailure();
            state_.paused = paused;
        }

        void on_playback_pause(bool paused) override
        {
            if (!paused && state_.recovery != Recovery::none)
            {
                resumeOnRecovery_ = true;
                fb2k::inMainThread2([this, selection = state_.selection] {
                    if (!quitting_ && state_.recovery != Recovery::none && state_.selection == selection)
                        playback_control::get()->pause(true);
                });
                return;
            }
            if (state_.paused == paused)
                return;
            const auto now = Clock::now();
            state_.seconds = state_.positionAt(now);
            state_.anchor = now;
            state_.paused = paused;
            if (state_.selection)
                publish();
        }

        void on_volume_change(float volume) override
        {
            const bool muted = volume == playback_control::volume_mute;
            if (state_.muted == muted)
                return;
            state_.muted = muted;
            if (state_.selection)
                publish();
        }

        void on_playback_edited(metadb_handle_ptr) override { }
        void on_playback_dynamic_info(const file_info &) override { }
        void on_playback_dynamic_info_track(const file_info &) override { }
        void on_playback_time(double) override { }

        void shutdown()
        {
            quitting_ = true;
            on_playback_stop(play_control::stop_reason_shutting_down);
            if (worker_.joinable())
            {
                worker_.request_stop();
                worker_.join();
            }
        }

    private:
        void clearSerialFailure()
        {
            std::lock_guard lock(mutex_);
            restartFailure_.reset();
        }

        void reportFailure(std::shared_ptr<const Selection> selection, std::string message, Recovery recovery)
        {
            fb2k::inMainThread([this, selection = std::move(selection), message = std::move(message), recovery] {
                if (quitting_ || state_.selection != selection)
                    return;

                auto control = playback_control_v3::get();
                metadb_handle_ptr track;
                if (!control->get_now_playing(track) || selection->song->path != track->get_path())
                    return;

                if (recovery == Recovery::fallback ||
                    (recovery == Recovery::reconnect && showReconnectDialog(message.c_str())))
                {
                    console::printf("RetroWave OPL3 Express %s: %s",
                        recovery == Recovery::fallback ? "could not start hardware playback" : "is waiting to reconnect",
                        message.c_str());
                    recoveryError_ = message;
                    resumeOnRecovery_ = !control->is_paused();
                    control->pause(true);
                    state_.paused = true;
                    state_.recovery = recovery;
                    on_playback_seek(control->playback_get_position());
                    return;
                }
                control->stop();
                showHardwareError(message.c_str());
            });
        }

        bool showReconnectDialog(const char * message)
        {
            reconnectDarkMode_ = std::make_unique<fb2k::CCoreDarkModeHooks>();
            reconnectDialog_ = createRetroWaveDialog(IDD_RECONNECT, reconnectDialogProcedure, reinterpret_cast<LPARAM>(this));
            if (!reconnectDialog_)
            {
                reconnectDarkMode_.reset();
                return false;
            }
            pfc::string8 detail(message);
            detail.replace_string("\n", "\r\n");
            setErrorDetails(pfc::wideFromUTF8(detail.c_str()).c_str());
            ShowWindow(reconnectDialog_, SW_SHOW);
            return true;
        }

        void setErrorDetails(const wchar_t * message)
        {
            const auto details = GetDlgItem(reconnectDialog_, IDC_RECONNECT_ERROR);
            SetWindowTextW(details, message);

            const auto dc = GetDC(details);
            if (!dc)
                return;
            const auto font = reinterpret_cast<HFONT>(SendMessageW(details, WM_GETFONT, 0, 0));
            const auto previous = SelectObject(dc, font);
            RECT bounds{};
            GetClientRect(details, &bounds);
            auto wrapped = bounds;
            const auto height = DrawTextW(dc, message, -1, &wrapped, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
            if (previous)
                SelectObject(dc, previous);
            ReleaseDC(details, dc);
            if (!height || height == bounds.bottom)
                return;

            const auto delta = height - bounds.bottom;
            const auto button = GetDlgItem(reconnectDialog_, IDCANCEL);
            RECT buttonBounds{}, windowBounds{};
            GetWindowRect(button, &buttonBounds);
            MapWindowPoints(nullptr, reconnectDialog_, reinterpret_cast<POINT *>(&buttonBounds), 2);
            GetWindowRect(reconnectDialog_, &windowBounds);
            SetWindowPos(details, nullptr, 0, 0, bounds.right, height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            SetWindowPos(button, nullptr, buttonBounds.left, buttonBounds.top + delta, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            SetWindowPos(reconnectDialog_, nullptr, windowBounds.left, windowBounds.top - delta / 2,
                windowBounds.right - windowBounds.left, windowBounds.bottom - windowBounds.top + delta, SWP_NOZORDER | SWP_NOACTIVATE);
        }

        static INT_PTR CALLBACK reconnectDialogProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
        {
            if (message == WM_INITDIALOG)
            {
                auto * self = reinterpret_cast<Playback *>(lParam);
                SetWindowLongPtrW(window, DWLP_USER, reinterpret_cast<LONG_PTR>(self));
                self->updateErrorIcon(window, retroWaveWindowDpi(window));
                self->reconnectDarkMode_->AddDialogWithControls(window);
                self->reconnectIcons_.update(window, *self->reconnectDarkMode_);
                modeless_dialog_manager::g_add(window);
                SetFocus(GetDlgItem(window, IDCANCEL));
                return FALSE;
            }
            auto * self = reinterpret_cast<Playback *>(GetWindowLongPtrW(window, DWLP_USER));
            if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wParam) == IDCANCEL))
            {
                if (self)
                    self->requestFallback();
                return TRUE;
            }
            if (message == WM_DESTROY)
            {
                modeless_dialog_manager::g_remove(window);
                if (self)
                {
                    self->reconnectIcons_.clear(window);
                    self->clearErrorIcon(window);
                    self->reconnectDialog_ = nullptr;
                }
            }
            if (self && (message == WM_DPICHANGED || message == WM_THEMECHANGED || message == WM_SETTINGCHANGE))
                self->reconnectIcons_.update(window, *self->reconnectDarkMode_, message == WM_DPICHANGED ? HIWORD(wParam) : 0);
            if (self && message == WM_DPICHANGED)
                self->updateErrorIcon(window, HIWORD(wParam));
            return FALSE;
        }

        void updateErrorIcon(HWND window, UINT dpi)
        {
            const auto stock = LoadIconW(nullptr, IDI_ERROR);
            if (!stock)
                return;
            const auto size = MulDiv(32, dpi, 96);
            const auto icon = static_cast<HICON>(CopyImage(stock, IMAGE_ICON, size, size, 0));
            SendDlgItemMessageW(window, IDC_RECONNECT_ICON, STM_SETICON, reinterpret_cast<WPARAM>(icon ? icon : stock), 0);
            if (errorIcon_)
                DestroyIcon(errorIcon_);
            errorIcon_ = icon;
        }

        void clearErrorIcon(HWND window)
        {
            if (errorIcon_)
            {
                SendDlgItemMessageW(window, IDC_RECONNECT_ICON, STM_SETICON, 0, 0);
                DestroyIcon(std::exchange(errorIcon_, nullptr));
            }
        }

        void closeReconnectDialog()
        {
            if (reconnectDialog_)
                DestroyWindow(reconnectDialog_);
            reconnectDarkMode_.reset();
        }

        void requestFallback()
        {
            if (state_.recovery != Recovery::reconnect)
                return;
            closeReconnectDialog();
            state_.recovery = Recovery::fallback;
            publish();
        }

        void resumePlayback(std::shared_ptr<const Selection> selection)
        {
            fb2k::inMainThread([this, selection = std::move(selection)] {
                if (quitting_ || state_.selection != selection || state_.recovery != Recovery::reconnect)
                    return;
                state_.recovery = Recovery::none;
                recoveryError_.clear();
                closeReconnectDialog();
                publish();
                if (resumeOnRecovery_)
                    playback_control::get()->pause(false);
            });
        }

        void finishFallback(std::shared_ptr<const Selection> selection, bool available)
        {
            fb2k::inMainThread([this, selection = std::move(selection), available] {
                if (quitting_ || state_.selection != selection || state_.recovery != Recovery::fallback)
                    return;
                auto control = playback_control_v3::get();
                if (!available)
                {
                    console::print("RetroWave OPL3 Express found no other enabled decoder for this track.");
                    control->stop();
                    return;
                }
                const auto & path = selection->song->path;
                std::erase_if(pending_, [&](const auto & choice) { return choice->song->path == path; });
                auto message = std::move(recoveryError_);
                const bool resume = resumeOnRecovery_;
                clearActive();
                {
                    // A decoder open has no playback flags. Only decline during recovery of this track.
                    std::lock_guard lock(mutex_);
                    restartFailure_ = PlaybackFailure{path, message};
                }
                console::print("RetroWave OPL3 Express is handing playback back to foobar2000.");
                control->restart();
                if (resume)
                    control->pause(false);
            });
        }

        void activate()
        {
            if (state_.selection || path_.empty())
                return;

            const auto match = std::ranges::find_if(pending_, [&](const auto & choice) {
                return choice->song->path == path_;
            });
            if (match == pending_.end())
                return;

            state_.selection = std::move(*match);
            pending_.erase(match);

            startWorker();
            publish();
        }

        void startWorker()
        {
            if (!worker_.joinable())
                worker_ = std::jthread([this](std::stop_token stop) { run(stop); });
        }

        void closePlayback(std::unique_ptr<HardwarePlayback> & hardware)
        {
            if (!hardware)
                return;
            try { hardware->stop(); }
            catch (const std::exception & error) { console::printf("RetroWave OPL3 Express could not clear notes: %s", error.what()); }
            hardware.reset();
        }

        void clearActive()
        {
            closeReconnectDialog();
            recoveryError_.clear();
            state_.selection.reset();
            state_.anchor = Clock::now();
            state_.seconds = 0.;
            state_.seeks = 0;
            state_.seekFade = {};
            state_.recovery = Recovery::none;
            publish();
        }

        void publish()
        {
            {
                std::lock_guard lock(mutex_);
                clock_ = state_;
            }
            wake_.set_state(true);
        }

        void run(std::stop_token stop)
        {
            pfc::winSetThreadDescription(GetCurrentThread(), L"RetroWave playback");
            const pfc::winHandle timer(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                TIMER_MODIFY_STATE | SYNCHRONIZE));
            const std::stop_callback notifyStop(stop, [this] { wake_.set_state(true); });
            std::optional<Clock::time_point> deadline;
            std::shared_ptr<const Selection> current;
            std::unique_ptr<HardwarePlayback> hardware;
            std::vector<unsigned> initializedPorts;
            unsigned lastPort = 0;
            std::string lastTarget;
            const auto rememberPort = [&](unsigned port) {
                if (std::ranges::find(initializedPorts, port) == initializedPorts.end())
                    initializedPorts.push_back(port);
                lastPort = port;
                lastTarget = serialPortTarget(port);
            };
            bool hardwareStarted = false;
            bool failed = false;
            bool checkedFallback = false;
            Clock::time_point nextReconnect{};

            while (!stop.stop_requested())
            {
                waitForPlaybackWake(wake_, timer.Get(), deadline);
                if (stop.stop_requested())
                    break;
                deadline.reset();
                PlaybackClock clock;
                std::optional<unsigned> manualReset;
                {
                    std::lock_guard lock(mutex_);
                    clock = clock_;
                    manualReset = std::exchange(requestedReset_, std::nullopt);
                }

                if (current != clock.selection)
                {
                    closePlayback(hardware);
                    current = std::move(clock.selection);
                    hardwareStarted = false;
                    failed = false;
                    checkedFallback = false;
                    nextReconnect = {};
                }

                if (manualReset)
                {
                    closePlayback(hardware);
                    try
                    {
                        Board board(*manualReset, false);
                        board.reset();
                        rememberPort(*manualReset);
                        console::printf("RetroWave OPL3 Express reset COM%u", *manualReset);
                    }
                    catch (const std::exception & error)
                    {
                        fb2k::inMainThread([this, message = std::string(error.what())] {
                            if (!quitting_)
                                showHardwareError(message.c_str());
                        });
                    }
                }

                if (!current)
                    continue;
                if (clock.recovery == Recovery::fallback)
                {
                    closePlayback(hardware);
                    if (!checkedFallback)
                    {
                        checkedFallback = true;
                        abort_callback_impl abort;
                        const std::stop_callback abortProbe(stop, [&abort] { abort.abort(); });
                        const bool available = hasFallbackDecoder(current->song->path.c_str(), abort);
                        if (!stop.stop_requested())
                            finishFallback(current, available);
                    }
                    continue;
                }
                const bool reconnecting = clock.recovery == Recovery::reconnect;
                if (failed && !reconnecting)
                    continue;
                if (reconnecting && Clock::now() < nextReconnect)
                {
                    deadline = nextReconnect;
                    continue;
                }

                try
                {
                    const double end = current->song->opl.frames / double(OplSong::rate);
                    if (!hardware && (reconnecting || (!clock.paused && clock.positionAt(Clock::now()) < end)))
                    {
                        const unsigned port = reconnecting ? selectedPort() : current->port;
                        const bool firstOpen = std::ranges::find(initializedPorts, port) == initializedPorts.end();
                        hardware = std::make_unique<HardwarePlayback>(*current->song, port, firstOpen);
                        rememberPort(port);
                    }
                    if (hardware)
                    {
                        deadline = hardware->update(clock);
                        hardwareStarted = true;
                        if (!deadline)
                            closePlayback(hardware);
                        else if (reconnecting && failed && hardware->hasRestored(clock.seeks))
                        {
                            failed = false;
                            resumePlayback(current);
                        }
                    }
                }
                catch (const SerialError & error)
                {
                    hardware.reset();
                    failed = true;
                    if (reconnecting)
                    {
                        nextReconnect = Clock::now() + reconnectInterval;
                        deadline = nextReconnect;
                    }
                    else if (!stop.stop_requested())
                        reportFailure(current, error.what(), hardwareStarted ? Recovery::reconnect : Recovery::fallback);
                }
                catch (const std::exception & error)
                {
                    hardware.reset();
                    failed = true;
                    if (!stop.stop_requested())
                        reportFailure(current, error.what(), Recovery::none);
                }
            }

            try
            {
                if (hardware)
                    hardware->resetOnShutdown();
                else if (lastPort && !lastTarget.empty() && serialPortTarget(lastPort) == lastTarget)
                {
                    Board board(lastPort, false);
                    if (serialPortTarget(lastPort) == lastTarget)
                        board.reset();
                }
            }
            catch (const std::exception & error)
            {
                console::printf("RetroWave OPL3 Express could not reset on shutdown: %s", error.what());
            }
        }

        bool quitting_ = false;
        HWND reconnectDialog_ = nullptr;
        HICON errorIcon_ = nullptr;
        OplWindowIcons reconnectIcons_;
        std::unique_ptr<fb2k::CCoreDarkModeHooks> reconnectDarkMode_;
        bool resumeOnRecovery_ = false;
        std::string recoveryError_;
        std::string path_;
        std::vector<std::shared_ptr<const Selection>> pending_;
        PlaybackClock state_;
        std::mutex mutex_;
        PlaybackClock clock_;
        std::optional<unsigned> requestedReset_;
        std::optional<PlaybackFailure> restartFailure_;
        win32_event wake_;
        std::jthread worker_;
    };

    play_callback_static_factory_t<Playback> playback;
    FB2K_RUN_ON_QUIT([] { playback.get_static_instance().shutdown(); });
}

void playOnBoard(std::shared_ptr<const Song> song, unsigned port)
{
    auto choice = std::make_shared<Selection>(Selection{ std::move(song), port });
    fb2k::inMainThread([choice = std::move(choice)] { playback.get_static_instance().prepare(choice); });
}

std::string playbackSerialFailure(std::string_view path)
{
    return playback.get_static_instance().serialFailure(path);
}

void resetBoard(unsigned port)
{
    fb2k::inMainThread([port] { playback.get_static_instance().requestReset(port); });
}
