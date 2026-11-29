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

// PhantomHMD settings panel: a Dear ImGui window for the headset preset, the gaze pipeline, head input and the
// inspection overlays. Changes apply immediately where they can (gaze, head, inspection) and are saved to
// settings.json; the headset preset applies the next time the app starts VR.
//
// - Its own top-level window, like the viewer: always on top and never activated, so the game keeps keyboard focus.
//   It is mouse-only as a result (no text entry). It stays above the viewer, also when the viewer is maximized.
// - Floating (its own window, with a title bar) or docked in the viewer (panel_docked): a borderless window over the
//   right edge of the viewer's client area, its full height, that follows the viewer (moves, resizes, minimizes). Docked,
//   it collapses to a small tab in the viewer's top right corner (panel_collapsed).
// - Its own thread, D3D11 device and swap chain, so it never touches the app's frame loop. It only renders while shown.
// - Opened and closed with P while looking, or from the viewer's window menu. It opens when the session starts if it
//   was open last time (panel_open, default 1). Its placement is saved in settings.json.
// - The hotkeys section rebinds keys: click a key, then press the new one (HeadInput captures it).

#ifdef PHANTOM_HMD

#include "capture.h"
#include "emulated_gaze.h"
#include "head_input.h"
#include "inspection.h"
#include "perf_hud.h"
#include "presets.h"

namespace phantomhmd {

    class SettingsPanel {
      public:
        struct Host {
            std::string applicationName;
            // The preset the session is running with.
            HeadsetPreset activePreset;
            // nullptr when the session has no emulated eye tracker.
            EmulatedGaze* gaze{nullptr};
            HeadInput* head{nullptr};
            Inspection* inspection{nullptr};
            PerfHud* perfHud{nullptr};
            Capture* capture{nullptr};
            // A one-line description of the session's view configuration.
            std::function<std::string()> describeSession;
        };

        SettingsPanel() = default;
        ~SettingsPanel();

        SettingsPanel(const SettingsPanel&) = delete;
        SettingsPanel& operator=(const SettingsPanel&) = delete;

        // Creates the (hidden) window on its thread.
        void Start(Host host);
        void Stop();

        // Show or hide the panel (a collapsed docked panel expands). Any thread.
        void Toggle();

        // The viewer window, or nullptr when it closes. Any thread.
        void SetViewerWindow(HWND hwnd);
        // The viewer moved, resized, changed z-order, minimized or was restored. Any thread.
        void OnViewerChanged();

      private:
        void ThreadMain();
        bool CreateDevice();
        void Render();
        void DrawContents();
        void DrawHeadset();
        void DrawGaze();
        void DrawHead();
        void DrawInspection();
        void DrawViewer();
        void DrawPerformance();
        void DrawHotkeys();
        void ApplyDpi(float scale);
        void SetVisible(bool visible);
        // Applies the visibility, docking and collapsing to the window, and keeps it above the viewer.
        void UpdatePlacement();
        bool GetDockedRect(RECT& rect) const;
        void SetDocked(bool docked);
        void SetCollapsed(bool collapsed);
        void SavePlacement();
        void FitHeightToContents(float contentHeight);
        void MarkChanged();

        static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
        LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

        Host m_host;
        std::thread m_thread;
        std::atomic<HWND> m_hwnd{nullptr};
        std::atomic<bool> m_visible{false};
        std::atomic<HWND> m_viewer{nullptr};
        // Panel thread only.
        bool m_docked{false};
        bool m_collapsed{false};
        // UpdatePlacement() is due after this frame (not in the middle of one).
        bool m_placementDue{false};
        // Floating: placed since it was created or undocked.
        bool m_placed{false};
        // Frames left before a new panel (no saved placement) fits its height to the contents; 0 = done.
        int m_fitFrames{0};
        float m_dpiScale{1.f};

        ComPtr<ID3D11Device> m_device;
        ComPtr<ID3D11DeviceContext> m_context;
        ComPtr<IDXGISwapChain1> m_swapchain;
        ComPtr<ID3D11RenderTargetView> m_rtv;
        UINT m_width{0}, m_height{0};
        bool m_resizePending{false};

        // Panel state (panel thread only).
        std::vector<HeadsetPreset> m_presets;
        std::string m_selectedPreset;
        bool m_gazeEnabled{true};
        // The hotkey waiting for a key press, or -1.
        int m_capturingHotkey{-1};
        std::string m_hotkeyNote;
        LONGLONG m_saveDue{0};
    };

} // namespace phantomhmd

#endif
