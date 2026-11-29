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

// PhantomHMD performance HUD: text and a frame time graph in the top left corner of the viewer (H while looking, or
// the settings panel; setting perf_hud, default 0). Viewer only: the app never sees it.
//
// The viewer's window thread draws it with GDI into a bitmap a few times a second (from frame_stats.h and the
// session state); the frame thread uploads the bitmap when it changed and blends it over the viewer image with the
// other viewer overlays (viewer_window.cpp). The warnings (API layers that intercept quad views, missed frames,
// the game without the keyboard focus) show while the HUD is off too.

#ifdef PHANTOM_HMD

namespace phantomhmd {

    struct HudLine {
        std::string text;
        uint32_t color{0xe0e0e0};  // 0xRRGGBB
    };

    class PerfHud {
      public:
        PerfHud() = default;
        ~PerfHud();

        PerfHud(const PerfHud&) = delete;
        PerfHud& operator=(const PerfHud&) = delete;

        // From settings.json (perf_hud).
        void Load();
        // To settings.json (without saving the file).
        void Store() const;

        bool IsEnabled() const {
            return m_enabled.load();
        }
        void SetEnabled(bool enabled);
        void Toggle();

        // Window thread: draws the lines, then (if not empty) the graph of frame intervals with a line at targetMs.
        void Render(const std::vector<HudLine>& lines,
                    const std::vector<float>& intervalsMs,
                    const std::vector<bool>& missed,
                    float targetMs,
                    float dpiScale);

        // Frame thread: the bitmap (premultiplied BGRA over black, alpha = coverage), when its version differs from
        // `version` (updated). Width or height 0 when there is nothing to show.
        bool GetBitmap(uint64_t& version, std::vector<uint32_t>& pixels, uint32_t& width, uint32_t& height) const;

      private:
        void ReleaseGdi();

        std::atomic<bool> m_enabled{false};

        // Window thread.
        HDC m_dc{nullptr};
        HFONT m_font{nullptr};
        float m_fontScale{0};
        HBITMAP m_bitmap{nullptr};
        HGDIOBJ m_previousBitmap{nullptr};
        HGDIOBJ m_previousFont{nullptr};
        uint32_t* m_bits{nullptr};
        uint32_t m_bitmapWidth{0}, m_bitmapHeight{0};

        mutable std::mutex m_mutex;
        std::vector<uint32_t> m_pixels;
        uint32_t m_width{0}, m_height{0};
        uint64_t m_version{0};
    };

} // namespace phantomhmd

#endif
