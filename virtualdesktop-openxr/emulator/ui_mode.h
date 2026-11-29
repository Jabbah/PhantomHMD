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

// PhantomHMD UI mode: the mouse over the viewer drives the game's VR menus.
//
// - The app's UI is taken to be its largest quad or cylinder layer, and the game window's client area to map onto
//   that layer's image edge to edge (true for games that draw the same UI to the desktop window, scaled).
// - With UI mode on, a cursor over an eye pane of the viewer is ray-cast through that eye's view onto the UI layer.
//   Where it hits, the game is told the cursor is at the matching point of its window:
//     - GetCursorPos() and GetCursorInfo() (detoured) return that point to the game's threads;
//     - mouse moves, clicks and the wheel are posted to the game window at that point, and the clicks are kept from
//       the viewer;
//     - TrackMouseEvent() leave tracking is dropped, so the game doesn't see the mouse leave its window, and the
//       game's SetCursorPos() is ignored.
//   Off the UI layer, the game's cursor stays at the last point. Outside the viewer, nothing is changed.
// - PhantomHMD's own threads read the real cursor (MarkOwnThread(), GetRealCursorPos()).
// - Toggled with U while looking, from the viewer's window menu or in the settings panel. On by default; the state is
//   saved (settings.json ui_mode, default 1) and a session starts with it.
// - The cursor is mapped through the viewer's layout and zoom (viewer_layout.h).
// - Not handled: the inset view and the magnifier (the mapping assumes the normal view), and games that read the
//   mouse only through Raw Input or DirectInput (their own cursor moves by relative motion instead).

#ifdef PHANTOM_HMD

namespace phantomhmd {

    // Posted to the viewer window when a click over it went to the app (UI mode), so the app gets the keyboard focus
    // too (viewer_focus_app).
    constexpr UINT k_viewerClickedMessage = WM_APP + 0x51;

    // The UI layer and the views the viewer shows, in the layer's frame (world, or head for a head-locked layer).
    struct UiTarget {
        bool valid{false};
        bool cylinder{false};
        ovrPosef eyePose[2]{};
        // The FOV each eye pane of the viewer shows.
        XrFovf eyeFov[2]{};
        ovrPosef layerPose{};
        // Quad: size in metres. Cylinder: radius, central angle (radians) and aspect ratio (width / height).
        ovrVector2f quadSize{};
        float radius{0};
        float centralAngle{0};
        float aspectRatio{1};
        // The layer's index in the frame and its image size, for the status text.
        uint32_t layerIndex{0};
        int32_t imageWidth{0};
        int32_t imageHeight{0};
    };

    class UiMode {
      public:
        static UiMode& Get();

        // Session start/end: installs and removes the detours. UI mode starts as ui_mode says (default on).
        void Start();
        void Stop();

        bool IsEnabled() const {
            return m_enabled.load();
        }
        // Also saves it to settings.json.
        void SetEnabled(bool enabled);
        void Toggle() {
            SetEnabled(!IsEnabled());
        }

        void SetViewerWindow(HWND hwnd) {
            m_viewerWindow = hwnd;
        }

        // Frame thread, every frame.
        void SetTarget(const UiTarget& target);

        // Hook thread: a mouse event (other than the look button). Returns true to swallow it (it was sent to the
        // game). While looking, only releases of presses that went to the game are taken.
        bool OnMouse(WPARAM message, const MSLLHOOKSTRUCT& event, bool looking);
        // Hook thread: looking started (the cursor no longer points at the UI).
        void OnLookStarted();

        // One line for the viewer's title and the panel (empty while off).
        std::string GetStatus() const;

        // The app's main window: its largest visible window that has no owner and isn't ours (the foreground one if
        // that qualifies). Any thread.
        static HWND FindAppWindow();
        // Whether the foreground window is one of the app's own (not the viewer or the panel).
        static bool AppHasFocus();
        // Gives the app's main window the foreground (and so the keyboard) unless the app has it already, or the window
        // is minimized. Windows may refuse unless the user just clicked one of our windows. True when the app has it.
        static bool FocusApp();

        // Our threads always see the real cursor.
        static void MarkOwnThread();
        static BOOL GetRealCursorPos(POINT* point);

        // Detour helpers (any thread).
        bool IsOverriding() const;
        // The game window and the point it is told the cursor is at, in its client area (caller's DPI context).
        bool GetOverridePoint(HWND& window, POINT& client) const;
        void NoteIgnoredSetCursorPos();

      private:
        UiMode() = default;

        // Viewer client point (physical pixels) -> UV on the UI layer. False when it misses.
        bool MapToLayer(const UiTarget& target, float clientX, float clientY, float clientWidth, float clientHeight,
                        float& u, float& v) const;
        void PostToGame(UINT message, WPARAM wParam, float u, float v, bool screenCoordinates);
        void EndOverride();

        std::atomic<bool> m_enabled{false};
        std::atomic<bool> m_started{false};
        std::atomic<HWND> m_viewerWindow{nullptr};

        mutable std::mutex m_mutex;
        UiTarget m_target;
        HWND m_gameWindow{nullptr};
        bool m_overriding{false};
        bool m_overUi{false};
        float m_u{0.5f};
        float m_v{0.5f};

        // Hook thread only: buttons whose press went to the game (0 left, 1 right, 2 middle, 3 X1, 4 X2).
        bool m_buttonPosted[5]{};
        std::atomic<bool> m_loggedSetCursorPos{false};
    };

} // namespace phantomhmd

#endif
