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

#pragma once

// PhantomHMD emulated eye tracker: the cursor over an eye pane of the viewer is the gaze.
//
// A sampler thread runs at the tracker rate. Each sample goes through this pipeline:
//   1. raw gaze: the cursor over an eye pane, mapped through that eye's FOV. Outside the panes the gaze holds its last
//      value, goes to the centre, or is lost (setting). While the head look key is held it holds its last value.
//   2. saccade generator (optional, replaces the cursor): random targets, a fixed pattern of targets, or a gaze script
//      (gaze_script.h). Saccade duration follows the main sequence (21 ms + 2.2 ms/deg), with a minimum-jerk profile.
//      K while looking restarts the pattern or the script (and reseeds the random numbers).
//   3. latency: the gaze returned is the sample from `latency` ago.
//   4. noise: Gaussian, per axis, in degrees.
//   5. loss: random dropouts (rate and duration), and a manual "gaze lost" toggle.
//   6. hold: the raw gaze as it was when the hold started, with no saccades, latency, noise or dropouts. Held with C
//      while looking, and automatically while the magnifier is on (so the inset stays put while the cursor moves the
//      loupe). Lock to centre (settings panel) and manual loss override it.
//   7. lock to centre: overrides everything.
// The gaze is one (cyclopean) direction in view space; it feeds XR_EXT_eye_gaze_interaction, the COMBINED_EYE_VARJO
// space and the foveated inner views.
//
// Settings (settings.json, see settings.h; read when the session is created, and editable live in the settings panel):
//   gaze_enabled           0 to report no eye tracker at all (default 1; read when the system is created)
//   gaze_rate              tracker rate in Hz (default 200)
//   gaze_latency           ms (default 0)
//   gaze_noise             standard deviation in millidegrees (default 0)
//   gaze_dropout_rate      random dropouts per minute (default 0 = off)
//   gaze_dropout_duration  ms (default 250)
//   gaze_outside           cursor outside the eye panes: 0 hold the last gaze, 1 centre, 2 gaze lost (default 0)
//   gaze_source            0 cursor, 1 random saccades, 2 saccade pattern, 3 script (default 0)
//   gaze_saccade_range     targets within +/- this many degrees of the centre (default 20)
//   gaze_fixation          mean fixation time between saccades in ms (default 400)
//   gaze_script            the gaze script: a file name in gaze_scripts\, or an absolute path (default example.json)
//   gaze_seed              seed for the noise, dropouts and random saccades, so they repeat from run to run; 0 seeds
//                          them differently every time (default 0)

#ifdef PHANTOM_HMD

#include "gaze_script.h"

namespace phantomhmd {

    // Commands from the hotkeys (head_input.cpp), applied immediately.
    enum class GazeCommand {
        CycleSource,
        ToggleLoss,
        ToggleHold,
        CycleLatency,
        CycleNoise,
        ToggleDropouts,
        Restart,  // the saccade pattern or script, from its start
    };

    // Where the gaze script is, for the panel, the title and capture metadata.
    struct GazeScriptStatus {
        std::string file;   // the gaze_script setting
        std::string error;  // why it didn't load (empty when it did)
        bool loaded{false};
        bool loop{false};
        uint32_t points{0};
        uint32_t point{0};  // 0-based
        uint32_t pass{0};   // completed loops
        bool finished{false};
        double seconds{0};  // since the script (re)started
        double passSeconds{0};
    };

    // The tunable part of the pipeline, as the settings panel edits it.
    struct GazeConfig {
        uint32_t source{0};  // 0 cursor, 1 random saccades, 2 saccade pattern, 3 script
        uint32_t rate{200};  // Hz
        float latencyMs{0};
        float noiseDegrees{0};
        float dropoutRatePerMinute{0};
        float dropoutDurationMs{250};
        uint32_t outside{0};  // 0 hold, 1 centre, 2 lost
        float saccadeRangeDegrees{20};
        float fixationMs{400};
        std::string script{"example.json"};
        uint32_t seed{0};
        // Live only, never saved.
        bool manualLoss{false};
        bool centreLock{false};
        bool hold{false};  // the manual hold (C), not the magnifier's

        // From settings.json (manualLoss, centreLock and hold are off).
        static GazeConfig Load();
        // To settings.json (without saving the file).
        void Store() const;
    };

    class EmulatedGaze {
      public:
        EmulatedGaze() = default;
        ~EmulatedGaze();

        EmulatedGaze(const EmulatedGaze&) = delete;
        EmulatedGaze& operator=(const EmulatedGaze&) = delete;

        // Whether the emulated eye tracker is advertised at all (setting gaze_enabled).
        static bool IsEnabledBySettings();

        // eyeFov: the FOV each eye pane of the viewer shows. eyeYaw: each eye's view direction as a view-space angle
        // (non-zero for canted displays). isLooking: whether the head look key is held.
        void Start(const XrFovf eyeFov[2], const float eyeYaw[2], std::function<bool()> isLooking);
        void Stop();
        bool IsRunning() const {
            return m_running.load();
        }

        // The viewer window, whose client area holds the two eye panes side by side (nullptr when there is none).
        void SetViewerWindow(HWND hwnd) {
            m_viewerWindow = hwnd;
        }

        // The gaze after the pipeline, as angles in view space (radians; x to the right, y up, like XrFovf angles)
        // and the age of the sample in seconds. False when the gaze is lost or the tracker isn't running.
        bool GetGaze(XrVector2f& angles, double* ageSeconds = nullptr) const;
        // The raw gaze (the cursor or the saccade generator, before latency, noise, loss and holds), as the last
        // sample took it. False when it was invalid (eg: the cursor outside the panes with "outside" set to lost).
        bool GetRawGaze(XrVector2f& angles) const;

        void OnCommand(GazeCommand command);

        // The live configuration (including hotkey changes), and changing it (applied immediately).
        GazeConfig GetConfig() const;
        void SetConfig(const GazeConfig& config);

        // The magnifier's hold (on while the magnifier is on), on top of the manual one.
        void SetAutoHold(bool hold);

        // A short description of the gaze state for the viewer's title.
        std::string GetStatus() const;
        GazeScriptStatus GetScriptStatus() const;

      private:
        enum Source { Cursor, RandomSaccades, PatternSaccades, Script, SourceCount };

        struct Sample {
            LONGLONG time;
            float x, y;     // radians
            float nx, ny;   // unit Gaussian noise, scaled by the current noise setting when read
            bool valid;
            bool dropped;   // in a random dropout
        };

        void ThreadMain();
        bool GetCursorGaze(float& x, float& y);
        void UpdateSaccadesLocked(LONGLONG now, float& x, float& y);
        void PickSaccadeTargetLocked(LONGLONG now);
        void RestartSaccadesLocked(float x, float y);
        // Restarts the current source's pattern or script (reloading the script file) and reseeds.
        void RestartSourceLocked();
        void UpdateScriptLocked(LONGLONG now, float& x, float& y, bool& valid);
        void SeedLocked();
        void SetHoldLocked(bool manual, bool automatic);
        std::string GetStatusLocked() const;
        void LogState(const char* what) const;
        double Seconds(LONGLONG qpcDelta) const {
            return qpcDelta / m_qpcFrequency;
        }

        std::thread m_thread;
        std::atomic<bool> m_running{false};
        wil::unique_event m_stopEvent;
        std::function<bool()> m_isLooking;
        std::atomic<HWND> m_viewerWindow{nullptr};
        XrFovf m_eyeFov[2]{};
        float m_eyeYaw[2]{};
        double m_qpcFrequency{1};

        // Settings (under m_mutex, except m_rate).
        std::atomic<uint32_t> m_rate{200};
        uint32_t m_outside{0};
        float m_saccadeRange{0};
        float m_fixationSeconds{0};
        float m_dropoutDuration{0};
        float m_configuredDropoutRate{0};

        // Live state (any thread, under m_mutex).
        mutable std::mutex m_mutex;
        Source m_source{Cursor};
        float m_latencySeconds{0};
        float m_noiseRadians{0};
        float m_dropoutRate{0};  // per second
        bool m_manualLoss{false};
        bool m_centreLock{false};
        bool m_manualHold{false};
        bool m_autoHold{false};
        float m_heldX{0}, m_heldY{0};

        // Sampler state (sampler thread, under m_mutex).
        std::deque<Sample> m_samples;
        float m_lastRawX{0}, m_lastRawY{0};
        bool m_lastRawValid{true};
        LONGLONG m_dropoutUntil{0};
        std::mt19937 m_random{std::random_device{}()};
        // Saccades: from (startX, startY) to (targetX, targetY), starting at saccadeStart and lasting saccadeDuration,
        // then fixating until nextSaccade.
        float m_saccadeStartX{0}, m_saccadeStartY{0};
        float m_saccadeTargetX{0}, m_saccadeTargetY{0};
        LONGLONG m_saccadeStart{0};
        double m_saccadeDuration{0};
        LONGLONG m_nextSaccade{0};
        uint32_t m_patternIndex{0};
        // Gaze script (loaded when the source becomes Script or restarts).
        std::string m_scriptFile;
        std::string m_scriptName;  // the file name, for the status and the log
        std::optional<GazeScript> m_script;
        std::string m_scriptError;
        LONGLONG m_scriptStart{0};
        GazeScriptState m_scriptState;
        uint32_t m_seed{0};
    };

} // namespace phantomhmd

#endif
