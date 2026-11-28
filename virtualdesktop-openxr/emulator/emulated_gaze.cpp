// MIT License
//
// Copyright(c) 2026 PhantomHMD contributors
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.

#include "pch.h"

#ifdef PHANTOM_HMD

#include "emulated_gaze.h"

#include "log.h"
#include "runtime.h"
#include "settings.h"
#include "utils.h"

namespace phantomhmd {

    using namespace virtualdesktop_openxr;
    using namespace virtualdesktop_openxr::log;

    namespace {

        constexpr float k_pi = 3.14159265358979f;
        constexpr float k_degrees = k_pi / 180.f;

        // Hotkey cycles.
        constexpr float k_latencySteps[] = {0.f, 0.02f, 0.05f, 0.1f, 0.2f};       // seconds
        constexpr float k_noiseSteps[] = {0.f, 0.5f, 1.f, 2.f, 4.f};              // degrees
        constexpr float k_defaultDropoutRate = 6.f;                               // per minute

        // Samples are kept this much longer than the latency.
        constexpr double k_historySeconds = 0.5;

        // The saccade pattern, in units of the saccade range.
        constexpr float k_pattern[][2] = {
            {0, 0}, {-1, 1}, {1, 1}, {1, -1}, {-1, -1}, {0, 0}, {-1, 0}, {1, 0}, {0, 1}, {0, -1}};

        float GetSetting(const char* name, float defaultValue) {
            return Settings::Get().GetNumber(name, defaultValue);
        }

        LONGLONG Now() {
            LARGE_INTEGER now{};
            QueryPerformanceCounter(&now);
            return now.QuadPart;
        }

        // The next value of a cycle: the first step above the current value, or the first step after the last.
        float NextStep(const float* steps, size_t count, float current) {
            for (size_t i = 0; i < count; i++) {
                if (steps[i] > current + 1e-6f) {
                    return steps[i];
                }
            }
            return steps[0];
        }

    } // namespace

    GazeConfig GazeConfig::Load() {
        GazeConfig config;
        config.source = (uint32_t)std::clamp(GetSetting("gaze_source", 0.f), 0.f, 2.f);
        config.rate = (uint32_t)std::clamp(GetSetting("gaze_rate", 200.f), 10.f, 2000.f);
        config.latencyMs = std::clamp(GetSetting("gaze_latency", 0.f), 0.f, 2000.f);
        config.noiseDegrees = std::clamp(GetSetting("gaze_noise", 0.f) / 1000.f, 0.f, 20.f);
        config.dropoutRatePerMinute = std::clamp(GetSetting("gaze_dropout_rate", 0.f), 0.f, 600.f);
        config.dropoutDurationMs = std::clamp(GetSetting("gaze_dropout_duration", 250.f), 1.f, 10000.f);
        config.outside = (uint32_t)std::clamp(GetSetting("gaze_outside", 0.f), 0.f, 2.f);
        config.saccadeRangeDegrees = std::clamp(GetSetting("gaze_saccade_range", 20.f), 1.f, 80.f);
        config.fixationMs = std::clamp(GetSetting("gaze_fixation", 400.f), 10.f, 10000.f);
        return config;
    }

    void GazeConfig::Store() const {
        auto& settings = Settings::Get();
        settings.SetNumber("gaze_source", (float)source);
        settings.SetNumber("gaze_rate", (float)rate);
        settings.SetNumber("gaze_latency", std::round(latencyMs));
        settings.SetNumber("gaze_noise", std::round(noiseDegrees * 1000.f));
        settings.SetNumber("gaze_dropout_rate", std::round(dropoutRatePerMinute));
        settings.SetNumber("gaze_dropout_duration", std::round(dropoutDurationMs));
        settings.SetNumber("gaze_outside", (float)outside);
        settings.SetNumber("gaze_saccade_range", std::round(saccadeRangeDegrees));
        settings.SetNumber("gaze_fixation", std::round(fixationMs));
    }

    EmulatedGaze::~EmulatedGaze() {
        Stop();
    }

    bool EmulatedGaze::IsEnabledBySettings() {
        return GetSetting("gaze_enabled", 1.f) != 0.f;
    }

    void EmulatedGaze::Start(const XrFovf eyeFov[2], const float eyeYaw[2], std::function<bool()> isLooking) {
        if (IsRunning()) {
            return;
        }

        LARGE_INTEGER frequency{};
        QueryPerformanceFrequency(&frequency);
        m_qpcFrequency = (double)frequency.QuadPart;
        m_eyeFov[0] = eyeFov[0];
        m_eyeFov[1] = eyeFov[1];
        m_eyeYaw[0] = eyeYaw[0];
        m_eyeYaw[1] = eyeYaw[1];
        m_isLooking = std::move(isLooking);

        m_configuredDropoutRate = 0;
        SetConfig(GazeConfig::Load());

        {
            std::unique_lock lock(m_mutex);
            m_samples.clear();
            m_lastRawX = m_lastRawY = 0;
            m_lastRawValid = true;
            m_dropoutUntil = 0;
            m_saccadeStartX = m_saccadeStartY = m_saccadeTargetX = m_saccadeTargetY = 0;
            m_saccadeStart = m_nextSaccade = Now();
            m_saccadeDuration = 0;
            m_patternIndex = 0;
            m_manualHold = m_autoHold = false;
            m_heldX = m_heldY = 0;
        }

        m_stopEvent.create(wil::EventOptions::ManualReset);
        m_thread = std::thread([this] { ThreadMain(); });
        m_running = true;

        Log("Emulated gaze: %u Hz, cursor outside the eye panes %s, saccades within %.0f deg, fixations %.0f ms, "
            "dropouts %.0f ms\n",
            m_rate.load(),
            m_outside == 0 ? "holds the gaze" : m_outside == 1 ? "centres the gaze" : "loses the gaze",
            m_saccadeRange / k_degrees,
            m_fixationSeconds * 1000.f,
            m_dropoutDuration * 1000.f);
        Log("Emulated gaze: while looking, G cycles the source, L toggles gaze loss, C holds the gaze, T cycles "
            "the latency, N the noise, B toggles random dropouts\n");
        LogState("start");
    }

    void EmulatedGaze::Stop() {
        if (!IsRunning()) {
            return;
        }
        m_running = false;
        m_stopEvent.SetEvent();
        m_thread.join();
        m_thread = {};
        m_stopEvent.reset();

        std::unique_lock lock(m_mutex);
        m_samples.clear();
    }

    void EmulatedGaze::ThreadMain() {
        SetThreadDescription(GetCurrentThread(), L"PhantomHMD Gaze");
        // Cursor and window coordinates in physical pixels.
        SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

        wil::unique_handle timer(
            CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS));
        if (!timer) {
            timer.reset(CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS));
        }
        const HANDLE handles[] = {m_stopEvent.get(), timer.get()};

        while (true) {
            const uint32_t rate = m_rate;
            float cursorX = 0, cursorY = 0;
            const bool overPane = GetCursorGaze(cursorX, cursorY);
            const bool looking = m_isLooking && m_isLooking();
            {
                std::unique_lock lock(m_mutex);
                const LONGLONG now = Now();

                // 1/2. Raw gaze: the cursor or the saccade generator.
                float x = m_lastRawX, y = m_lastRawY;
                bool valid = m_lastRawValid;
                const bool held = m_manualHold || m_autoHold;
                if (held) {
                    // 6 (hold): the held gaze, with no saccades, noise or dropouts.
                    x = m_heldX;
                    y = m_heldY;
                    valid = true;
                } else if (m_source == Cursor) {
                    if (looking) {
                        // Hold: the cursor is pinned (or moved away) while the head is steered.
                    } else if (overPane) {
                        x = cursorX;
                        y = cursorY;
                        valid = true;
                    } else if (m_outside == 1) {
                        x = y = 0;
                        valid = true;
                    } else if (m_outside == 2) {
                        valid = false;
                    }
                } else {
                    UpdateSaccadesLocked(now, x, y);
                    valid = true;
                }
                m_lastRawX = x;
                m_lastRawY = y;
                m_lastRawValid = valid;

                // 5 (random part). Dropouts start at random with the given rate and last the given duration.
                bool dropped = !held && now < m_dropoutUntil;
                if (!held && !dropped && m_dropoutRate > 0) {
                    std::uniform_real_distribution<float> uniform(0.f, 1.f);
                    if (uniform(m_random) < m_dropoutRate / rate) {
                        m_dropoutUntil = now + (LONGLONG)(m_dropoutDuration * m_qpcFrequency);
                        dropped = true;
                    }
                }

                // 4. Noise, drawn per sample and scaled by the noise setting when read.
                std::normal_distribution<float> normal(0.f, 1.f);
                Sample sample;
                sample.time = now;
                sample.x = x;
                sample.y = y;
                sample.nx = held ? 0.f : normal(m_random);
                sample.ny = held ? 0.f : normal(m_random);
                sample.valid = valid;
                sample.dropped = dropped;
                m_samples.push_back(sample);

                // 3. Keep enough history for the latency.
                const LONGLONG keep = (LONGLONG)((m_latencySeconds + k_historySeconds) * m_qpcFrequency);
                while (m_samples.size() > 1 && now - m_samples.front().time > keep) {
                    m_samples.pop_front();
                }
            }

            LARGE_INTEGER due{};
            due.QuadPart = -(LONGLONG)(10'000'000 / rate);
            SetWaitableTimer(timer.get(), &due, 0, nullptr, nullptr, FALSE);
            if (WaitForMultipleObjects((DWORD)std::size(handles), handles, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) {
                break;
            }
        }
    }

    // The cursor over an eye pane of the viewer, as view-space angles through that eye's FOV. The pane shows the
    // eye's FOV linearly in tangent space.
    bool EmulatedGaze::GetCursorGaze(float& x, float& y) {
        const HWND hwnd = m_viewerWindow;
        if (!hwnd || !IsWindowVisible(hwnd) || IsIconic(hwnd)) {
            return false;
        }

        POINT cursor{};
        RECT client{};
        if (!GetCursorPos(&cursor) || !GetClientRect(hwnd, &client) || !ScreenToClient(hwnd, &cursor)) {
            return false;
        }
        const LONG paneWidth = client.right / 2;
        if (paneWidth <= 0 || client.bottom <= 0 || cursor.x < 0 || cursor.x >= 2 * paneWidth || cursor.y < 0 ||
            cursor.y >= client.bottom) {
            return false;
        }

        const uint32_t eye = cursor.x < paneWidth ? 0 : 1;
        const float u = ((cursor.x - eye * paneWidth) + 0.5f) / paneWidth;
        const float v = (cursor.y + 0.5f) / client.bottom;
        const XrFovf& fov = m_eyeFov[eye];
        const float tanX = std::tan(fov.angleLeft) + u * (std::tan(fov.angleRight) - std::tan(fov.angleLeft));
        const float tanY = std::tan(fov.angleUp) - v * (std::tan(fov.angleUp) - std::tan(fov.angleDown));
        // The pane shows the eye's own view; a canted eye's view is turned by its yaw.
        x = std::atan(tanX) + m_eyeYaw[eye];
        y = std::atan(tanY);
        return true;
    }

    void EmulatedGaze::UpdateSaccadesLocked(LONGLONG now, float& x, float& y) {
        if (now >= m_nextSaccade) {
            // Start the next saccade from wherever the gaze is now.
            m_saccadeStartX = x;
            m_saccadeStartY = y;
            PickSaccadeTargetLocked(now);
        }

        // Minimum-jerk profile over the saccade, then fixation on the target.
        const double t = Seconds(now - m_saccadeStart);
        float s = 1.f;
        if (m_saccadeDuration > 0 && t < m_saccadeDuration) {
            const float tau = (float)(std::max(t, 0.0) / m_saccadeDuration);
            s = tau * tau * tau * (10.f - 15.f * tau + 6.f * tau * tau);
        }
        x = m_saccadeStartX + (m_saccadeTargetX - m_saccadeStartX) * s;
        y = m_saccadeStartY + (m_saccadeTargetY - m_saccadeStartY) * s;
    }

    void EmulatedGaze::PickSaccadeTargetLocked(LONGLONG now) {
        if (m_source == PatternSaccades) {
            m_patternIndex = (m_patternIndex + 1) % (uint32_t)std::size(k_pattern);
            m_saccadeTargetX = k_pattern[m_patternIndex][0] * m_saccadeRange;
            m_saccadeTargetY = k_pattern[m_patternIndex][1] * m_saccadeRange;
        } else {
            // Random targets in the range, at least 1 degree away.
            std::uniform_real_distribution<float> uniform(-m_saccadeRange, m_saccadeRange);
            for (int i = 0; i < 8; i++) {
                m_saccadeTargetX = uniform(m_random);
                m_saccadeTargetY = uniform(m_random);
                if (std::hypot(m_saccadeTargetX - m_saccadeStartX, m_saccadeTargetY - m_saccadeStartY) >= k_degrees) {
                    break;
                }
            }
        }

        // Main sequence: duration grows linearly with the amplitude (peak velocity ~1.875 x amplitude / duration,
        // eg: ~440 deg/s for 10 deg).
        const float amplitude =
            std::hypot(m_saccadeTargetX - m_saccadeStartX, m_saccadeTargetY - m_saccadeStartY) / k_degrees;
        m_saccadeDuration = 0.021 + 0.0022 * amplitude;
        m_saccadeStart = now;

        std::uniform_real_distribution<float> jitter(0.5f, 1.5f);
        const double fixation = m_source == PatternSaccades ? m_fixationSeconds : m_fixationSeconds * jitter(m_random);
        m_nextSaccade = now + (LONGLONG)((m_saccadeDuration + fixation) * m_qpcFrequency);
    }

    bool EmulatedGaze::GetGaze(XrVector2f& angles, double* ageSeconds) const {
        std::unique_lock lock(m_mutex);
        if (m_samples.empty()) {
            return false;
        }

        // 7. Lock to centre overrides everything.
        if (m_centreLock) {
            angles = {0, 0};
            if (ageSeconds) {
                *ageSeconds = 0;
            }
            return true;
        }

        // 5 (manual part).
        if (m_manualLoss) {
            return false;
        }

        // 6 (hold): exactly the held gaze, at once.
        if (m_manualHold || m_autoHold) {
            angles = {m_heldX, m_heldY};
            if (ageSeconds) {
                *ageSeconds = 0;
            }
            return true;
        }

        // 3. Latency: the newest sample at least `latency` old.
        const LONGLONG now = Now();
        const LONGLONG target = now - (LONGLONG)(m_latencySeconds * m_qpcFrequency);
        auto it = m_samples.rbegin();
        while (it != m_samples.rend() && it->time > target) {
            ++it;
        }
        if (it == m_samples.rend()) {
            // Not enough history yet (just started).
            return false;
        }

        const Sample& sample = *it;
        if (!sample.valid || sample.dropped) {
            return false;
        }

        // 4. Noise.
        angles.x = sample.x + sample.nx * m_noiseRadians;
        angles.y = sample.y + sample.ny * m_noiseRadians;
        if (ageSeconds) {
            *ageSeconds = Seconds(now - sample.time);
        }
        return true;
    }

    bool EmulatedGaze::GetRawGaze(XrVector2f& angles) const {
        std::unique_lock lock(m_mutex);
        angles = {m_lastRawX, m_lastRawY};
        return m_running && m_lastRawValid;
    }

    void EmulatedGaze::OnCommand(GazeCommand command) {
        const char* what = "";
        {
            std::unique_lock lock(m_mutex);
            switch (command) {
            case GazeCommand::CycleSource:
                m_source = (Source)((m_source + 1) % SourceCount);
                if (m_source != Cursor) {
                    RestartSaccadesLocked(m_lastRawX, m_lastRawY);
                    m_patternIndex = (uint32_t)std::size(k_pattern) - 1;
                }
                what = "source";
                break;
            case GazeCommand::ToggleLoss:
                m_manualLoss = !m_manualLoss;
                what = "loss";
                break;
            case GazeCommand::ToggleHold:
                SetHoldLocked(!m_manualHold, m_autoHold);
                what = "hold";
                break;
            case GazeCommand::CycleLatency:
                m_latencySeconds = NextStep(k_latencySteps, std::size(k_latencySteps), m_latencySeconds);
                what = "latency";
                break;
            case GazeCommand::CycleNoise:
                m_noiseRadians =
                    NextStep(k_noiseSteps, std::size(k_noiseSteps), m_noiseRadians / k_degrees) * k_degrees;
                what = "noise";
                break;
            case GazeCommand::ToggleDropouts:
                if (m_dropoutRate > 0) {
                    m_dropoutRate = 0;
                } else {
                    m_dropoutRate = m_configuredDropoutRate > 0 ? m_configuredDropoutRate : k_defaultDropoutRate / 60.f;
                }
                m_dropoutUntil = 0;
                what = "dropouts";
                break;
            }
        }
        LogState(what);
    }

    GazeConfig EmulatedGaze::GetConfig() const {
        std::unique_lock lock(m_mutex);
        GazeConfig config;
        config.source = (uint32_t)m_source;
        config.rate = m_rate;
        config.latencyMs = m_latencySeconds * 1000.f;
        config.noiseDegrees = m_noiseRadians / k_degrees;
        config.dropoutRatePerMinute = m_dropoutRate * 60.f;
        config.dropoutDurationMs = m_dropoutDuration * 1000.f;
        config.outside = m_outside;
        config.saccadeRangeDegrees = m_saccadeRange / k_degrees;
        config.fixationMs = m_fixationSeconds * 1000.f;
        config.manualLoss = m_manualLoss;
        config.centreLock = m_centreLock;
        config.hold = m_manualHold;
        return config;
    }

    void EmulatedGaze::SetConfig(const GazeConfig& config) {
        std::unique_lock lock(m_mutex);
        const Source source = (Source)std::min(config.source, (uint32_t)SourceCount - 1);
        if (source != m_source && source != Cursor) {
            RestartSaccadesLocked(m_lastRawX, m_lastRawY);
            m_patternIndex = (uint32_t)std::size(k_pattern) - 1;
        }
        m_source = source;
        m_rate = std::clamp(config.rate, 10u, 2000u);
        m_latencySeconds = std::clamp(config.latencyMs, 0.f, 2000.f) / 1000.f;
        m_noiseRadians = std::clamp(config.noiseDegrees, 0.f, 20.f) * k_degrees;
        const float dropoutRate = std::clamp(config.dropoutRatePerMinute, 0.f, 600.f) / 60.f;
        if (dropoutRate != m_dropoutRate) {
            m_dropoutUntil = 0;
        }
        m_dropoutRate = dropoutRate;
        if (dropoutRate > 0) {
            // What B turns back on.
            m_configuredDropoutRate = dropoutRate;
        }
        m_dropoutDuration = std::clamp(config.dropoutDurationMs, 1.f, 10000.f) / 1000.f;
        m_outside = std::min(config.outside, 2u);
        m_saccadeRange = std::clamp(config.saccadeRangeDegrees, 1.f, 80.f) * k_degrees;
        m_fixationSeconds = std::clamp(config.fixationMs, 10.f, 10000.f) / 1000.f;
        m_manualLoss = config.manualLoss;
        m_centreLock = config.centreLock;
        SetHoldLocked(config.hold, m_autoHold);
    }

    void EmulatedGaze::SetAutoHold(bool hold) {
        {
            std::unique_lock lock(m_mutex);
            if (hold == m_autoHold) {
                return;
            }
            SetHoldLocked(m_manualHold, hold);
        }
        LogState(hold ? "magnifier on" : "magnifier off");
    }

    void EmulatedGaze::SetHoldLocked(bool manual, bool automatic) {
        const bool wasHeld = m_manualHold || m_autoHold;
        m_manualHold = manual;
        m_autoHold = automatic;
        const bool held = m_manualHold || m_autoHold;
        if (held && !wasHeld) {
            // Hold the raw gaze (before latency and noise). The hold keys are pressed while looking, when the raw gaze
            // already holds, so this is where the gaze was before the look key went down.
            m_heldX = m_lastRawX;
            m_heldY = m_lastRawY;
        } else if (!held && wasHeld && m_source != Cursor) {
            // Saccade from the held gaze on.
            RestartSaccadesLocked(m_heldX, m_heldY);
        }
    }

    void EmulatedGaze::RestartSaccadesLocked(float x, float y) {
        m_saccadeStartX = m_saccadeTargetX = x;
        m_saccadeStartY = m_saccadeTargetY = y;
        m_saccadeDuration = 0;
        m_saccadeStart = m_nextSaccade = Now();
    }

    std::string EmulatedGaze::GetStatus() const {
        std::unique_lock lock(m_mutex);
        static const char* const sources[] = {"cursor", "random saccades", "saccade pattern"};
        std::string status = fmt::format("gaze: {}", sources[m_source]);
        if (m_latencySeconds > 0) {
            status += fmt::format(", {:.0f} ms", m_latencySeconds * 1000.f);
        }
        if (m_noiseRadians > 0) {
            status += fmt::format(", noise {:.1f} deg", m_noiseRadians / k_degrees);
        }
        if (m_dropoutRate > 0) {
            status += fmt::format(", dropouts {:.0f}/min", m_dropoutRate * 60.f);
        }
        if (m_manualLoss) {
            status += ", LOST";
        }
        if (m_centreLock) {
            status += ", CENTRE";
        } else if (m_manualHold || m_autoHold) {
            status += ", HELD";
        }
        return status;
    }

    void EmulatedGaze::LogState(const char* what) const {
        Log("Emulated gaze (%s): %s\n", what, GetStatus().c_str());
    }

} // namespace phantomhmd

#endif
