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

// PhantomHMD viewer layout and zoom: which eyes the viewer shows, how they are arranged, and how far it is zoomed in.
//
// - Layouts: both eyes side by side (the default), stacked (left above right), the left eye only, the right eye only.
//   The viewer's client area keeps the layout's aspect ratio; on a change the window keeps its width and top left
//   and its height is refitted.
// - Zoom (1x to 8x): each pane shows the central 1/zoom of its eye's image (in tangent space, about the image's
//   centre), drawn from a mirror image rendered larger so it stays sharp.
// - ViewerPanes is the one mapping between viewer pixels and each eye's view: the viewer's drawing, the emulated gaze,
//   UI mode and the viewer overlays all use it, so they line up with what is shown.
// - Saved in settings.json (viewer_layout: "both", "stacked", "left", "right"; viewer_zoom). Changed with Y (layout),
//   = and - (zoom), 0 (reset zoom) and the wheel while looking, the viewer's window menu and the settings panel.

#ifdef PHANTOM_HMD

namespace phantomhmd {

    enum class ViewerLayout : uint32_t { SideBySide, Stacked, LeftEye, RightEye, Count };

    constexpr float k_viewerMinZoom = 1.f;
    constexpr float k_viewerMaxZoom = 8.f;

    // The settings.json value ("both", "stacked", "left", "right").
    const char* GetViewerLayoutName(ViewerLayout layout);
    // For menus and the panel ("Both eyes side by side"...).
    const char* DescribeViewerLayout(ViewerLayout layout);

    // One eye pane of the viewer: where it is in the client area and which part of the eye's view it shows (tangents
    // of the view angles: left < right, down < up).
    struct ViewerPane {
        uint32_t eye{0};
        float x{0}, y{0}, width{0}, height{0};
        float left{0}, right{0}, up{0}, down{0};

        bool Contains(float px, float py) const {
            return px >= x && py >= y && px < x + width && py < y + height;
        }
        // Client pixel -> tangent in the eye's view, and back.
        XrVector2f ToTangent(float px, float py) const {
            return {left + (px - x) / width * (right - left), up - (py - y) / height * (up - down)};
        }
        XrVector2f ToClient(float tanX, float tanY) const {
            return {x + (tanX - left) / (right - left) * width, y + (up - tanY) / (up - down) * height};
        }
    };

    struct ViewerPanes {
        uint32_t count{0};
        ViewerPane panes[2]{};

        // The panes of a client area of that size. fov: each eye's full FOV (as OVRNull draws it in the mirror).
        static ViewerPanes Make(float clientWidth, float clientHeight, ViewerLayout layout, float zoom,
                                const XrFovf fov[2]);
        // The current layout and zoom.
        static ViewerPanes Make(float clientWidth, float clientHeight, const XrFovf fov[2]);

        // The pane under a client pixel, or nullptr.
        const ViewerPane* At(float px, float py) const;
        // The pane that shows an eye, or nullptr.
        const ViewerPane* ForEye(uint32_t eye) const;
    };

    // Client width / height for a layout, given one eye's image width / height.
    float GetViewerAspect(ViewerLayout layout, float eyeAspect);

    // The layout and zoom in use. Any thread.
    class ViewerView {
      public:
        static ViewerView& Get();

        // From settings.json, at session start.
        void Load();

        ViewerLayout GetLayout() const {
            return m_layout;
        }
        float GetZoom() const {
            return m_zoom;
        }

        // These save to settings.json and log. A layout change asks the viewer window to refit.
        void SetLayout(ViewerLayout layout);
        void CycleLayout();
        // saveNow false: only set in settings.json, for the caller to save later (the panel's slider).
        void SetZoom(float zoom, bool saveNow = true);
        // By a factor of 2^(1/4) per step (4 steps double it); the wheel steps by its notches.
        void ZoomBy(float steps);
        void ResetZoom();

        // The viewer window, which gets k_layoutChangedMessage when the layout changes (nullptr when it closes).
        void SetViewerWindow(HWND hwnd) {
            m_viewerWindow = hwnd;
        }
        static constexpr UINT k_layoutChangedMessage = WM_APP + 13;

        // For the viewer's title: "" when the default (side by side, 1x), else eg: "Left eye 2.0x".
        std::string GetStatus() const;

      private:
        ViewerView() = default;
        void SaveZoom(bool saveNow);

        std::atomic<ViewerLayout> m_layout{ViewerLayout::SideBySide};
        std::atomic<float> m_zoom{1.f};
        std::atomic<HWND> m_viewerWindow{nullptr};
    };

} // namespace phantomhmd

#endif // PHANTOM_HMD
