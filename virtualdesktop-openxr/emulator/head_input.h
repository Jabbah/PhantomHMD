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

// PhantomHMD head input: mouse and keyboard steer the emulated head while the game keeps focus.
//
// - Input comes from low-level hooks (WH_MOUSE_LL, WH_KEYBOARD_LL) on a dedicated thread. Raw Input is not used: we
//   run inside the game's process, and Raw Input registration is per process, so registering it would take the
//   game's own keyboard/mouse registration away from it.
// - The keys are configurable (see hotkeys.h); the defaults are given here.
// - Holding a look key (mouse side button "back", Right Ctrl, or with look_left_ctrl Left Ctrl while the app or its
//   console window has the focus) turns mouse movement into yaw/pitch. While looking, mouse movement, wheel and clicks are swallowed, so the game does not see them. The hook only stops mouse
//   messages; Raw Input still reports swallowed mouse events, so GetRawInputData()/GetRawInputBuffer() are detoured
//   (Detours, in-process) to blank the mouse data the game reads back while looking.
//   GameInput is not covered. The look mouse button is always blanked.
// - Numpad keys move the head (8/2 forward/back, 4/6 left/right, 9/3 up/down) and Numpad 5 recentres. These keys,
//   Right Ctrl and Mouse Back are always swallowed while the hooks are installed, so they never reach the game; Left
//   Ctrl only when it goes down while the app has the focus (it then doesn't reach the game either).
// - For keyboards without a numpad: while a look key is held, W/S move forward/back, A/D left/right, E/Q up/down and
//   R recentres. Also while looking: O toggles the quad-views inset outline, P opens or closes the settings panel,
//   X takes a capture (see capture.h), H toggles the performance HUD (see perf_hud.h), I/M/V are inspection commands
//   (see inspection.h) and G/L/C/T/N/B/K are gaze commands (see emulated_gaze.h). Those
//   keys are only taken while looking (a key keeps going to whoever got its press until it is released), so the game
//   still gets them the rest of the time.
// - The settings panel rebinds keys by capturing the next key press (BeginKeyCapture), which is swallowed.
// - Settings (settings.json, see settings.h; read when the session is created, and editable live in the settings panel):
//     look_sensitivity  millidegrees per pixel of cursor movement (default 150)
//     look_invert_y     1 to invert pitch (default 0)
//     move_speed        millimetres per second (default 500)
//     inset_outline     1 to show the quad-views inset outline when the session starts (default 1)
//     look_left_ctrl    1 to make Left Ctrl a look key too (default 0)

#ifdef PHANTOM_HMD

#include "emulated_gaze.h"
#include "hotkeys.h"
#include "inspection.h"

namespace phantomhmd {

    // Commands from the hotkeys for the capture and the performance HUD.
    enum class ToolCommand {
        Capture,
        TogglePerfHud,
    };

    struct HeadConfig {
        float sensitivity{150};  // millidegrees per pixel
        bool invertY{false};
        float moveSpeed{500};  // mm/s
        bool insetOutline{true};
        bool leftCtrlLooks{false};
        HotkeyBindings hotkeys{HotkeyBindings::Defaults()};

        static HeadConfig Load();
        // To settings.json (without saving the file).
        void Store() const;
    };

    class HeadInput {
      public:
        HeadInput() = default;
        ~HeadInput();

        HeadInput(const HeadInput&) = delete;
        HeadInput& operator=(const HeadInput&) = delete;

        void Start();
        void Stop();
        bool IsRunning() const {
            return m_thread.joinable();
        }

        // The head pose relative to the tracking origin, with key movement integrated up to now.
        ovrPosef GetPose();

        // Whether the quad-views inset outline is shown (toggled with O while looking).
        bool IsInsetOutlineEnabled() const {
            return m_insetOutline.load();
        }

        HeadConfig GetConfig() const;
        void SetConfig(const HeadConfig& config);
        void Recentre();

        // Whether a look key is held (the head is being steered).
        bool IsLooking() const {
            return m_lookingPublic.load();
        }

        // Key capture for rebinding: the next key pressed (anywhere) is taken and swallowed instead of acting;
        // Escape cancels.
        enum class KeyCapture { Idle, Waiting, Captured, Cancelled };
        void BeginKeyCapture() {
            m_capturedKey = 0;
            m_keyCapture = KeyCapture::Waiting;
        }
        void CancelKeyCapture() {
            m_keyCapture = KeyCapture::Idle;
        }
        // Captured or Cancelled once (then back to Idle), with the key when Captured.
        KeyCapture PollKeyCapture(uint32_t& key) {
            KeyCapture state = m_keyCapture.load();
            if (state == KeyCapture::Captured || state == KeyCapture::Cancelled) {
                key = m_capturedKey;
                m_keyCapture.compare_exchange_strong(state, KeyCapture::Idle);
            }
            return state;
        }

        // Receives the gaze command keys, on the hook thread. Set before Start().
        void SetGazeCommandHandler(std::function<void(GazeCommand)> handler) {
            m_gazeCommandHandler = std::move(handler);
        }

        // Receives the inspection command keys, on the hook thread. Set before Start().
        void SetInspectionCommandHandler(std::function<void(InspectionCommand)> handler) {
            m_inspectionCommandHandler = std::move(handler);
        }

        // Receives the capture and HUD keys (X and H while looking), on the hook thread. Set before Start().
        void SetToolCommandHandler(std::function<void(ToolCommand)> handler) {
            m_toolCommandHandler = std::move(handler);
        }

        // Receives the settings panel key (P while looking), on the hook thread. Set before Start().
        void SetPanelToggleHandler(std::function<void()> handler) {
            m_panelToggleHandler = std::move(handler);
        }

      private:
        enum MoveKey { Forward, Backward, Left, Right, Up, Down, MoveKeyCount };
        // Who has a key that is down: nobody (not seen going down), the game, the key capture, or one of our actions
        // (k_ownerAction + the Hotkey, or + k_hotkeyCount for Left Ctrl looking).
        static constexpr uint8_t k_ownerNone = 0;
        static constexpr uint8_t k_ownerGame = 1;
        static constexpr uint8_t k_ownerCapture = 2;
        static constexpr uint8_t k_ownerAction = 3;
        static constexpr uint32_t k_leftCtrlLook = k_hotkeyCount;

        void ThreadMain();
        void OnHotkey(uint32_t action, bool down);
        bool OnKeyboard(WPARAM message, const KBDLLHOOKSTRUCT& event);
        bool OnMouse(WPARAM message, const MSLLHOOKSTRUCT& event);
        void SetLooking(bool looking);
        static bool IsAppForeground();
        void IntegrateMovementLocked(LONGLONG now);
        void RecentreLocked();

        static LRESULT CALLBACK KeyboardProc(int code, WPARAM wParam, LPARAM lParam);
        static LRESULT CALLBACK MouseProc(int code, WPARAM wParam, LPARAM lParam);

        std::thread m_thread;
        std::atomic<DWORD> m_threadId{0};

        // Settings (set from any thread).
        std::atomic<float> m_radiansPerPixel{0};
        std::atomic<bool> m_invertY{false};
        std::atomic<float> m_metersPerSecond{0};
        std::atomic<bool> m_leftCtrlLooks{false};

        // Look state (hook thread only).
        bool m_lookByButton{false};
        int m_lookButtonHeld{-1};
        bool m_lookByKey{false};
        bool m_lookByLeftCtrl{false};
        bool m_looking{false};
        POINT m_anchor{};
        POINT m_restoreCursor{};
        bool m_restoreCursorPending{false};
        // Mouse buttons whose "down" was swallowed, so their "up" must be swallowed too.
        bool m_buttonDownSwallowed[5]{};
        // Indexed by key code (see hotkeys.h). Whoever got a key's press keeps it (including auto-repeat) until it
        // is released, even if the bindings change meanwhile.
        uint8_t m_keyOwner[k_keyCodeCount]{};
        std::atomic<KeyCapture> m_keyCapture{KeyCapture::Idle};
        std::atomic<uint32_t> m_capturedKey{0};

        std::atomic<bool> m_insetOutline{true};
        std::atomic<bool> m_lookingPublic{false};
        std::function<void(GazeCommand)> m_gazeCommandHandler;
        std::function<void()> m_panelToggleHandler;
        std::function<void(ToolCommand)> m_toolCommandHandler;
        std::function<void(InspectionCommand)> m_inspectionCommandHandler;

        // Head state (shared with the frame thread).
        std::mutex m_poseMutex;
        float m_yaw{0};
        float m_pitch{0};
        OVR::Vector3f m_position{0, 0, 0};
        // [0] numpad keys, [1] letter keys.
        bool m_moveKeyDown[2][MoveKeyCount]{};
        LONGLONG m_lastIntegration{0};
        double m_qpcFrequency{1};

        static std::atomic<HeadInput*> s_instance;
    };

} // namespace phantomhmd

#endif
