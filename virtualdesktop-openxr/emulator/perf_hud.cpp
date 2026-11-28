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

#include "perf_hud.h"

#include "log.h"
#include "settings.h"

namespace phantomhmd {

    using namespace virtualdesktop_openxr::log;

    namespace {

        constexpr float k_fontSize = 13.f;  // logical pixels
        constexpr float k_padding = 6.f;
        constexpr uint32_t k_graphLines = 4;  // graph height, in text lines
        constexpr float k_minGraphWidth = 240.f;
        constexpr float k_maxGraphWidth = 480.f;
        constexpr uint32_t k_maxSize = 4096;

        COLORREF toColorRef(uint32_t rgb) {
            return RGB((rgb >> 16) & 0xff, (rgb >> 8) & 0xff, rgb & 0xff);
        }

    } // namespace

    PerfHud::~PerfHud() {
        ReleaseGdi();
    }

    void PerfHud::Load() {
        m_enabled = Settings::Get().GetNumber("perf_hud", 0.f) != 0.f;
    }

    void PerfHud::Store() const {
        Settings::Get().SetNumber("perf_hud", m_enabled ? 1.f : 0.f);
    }

    void PerfHud::SetEnabled(bool enabled) {
        if (m_enabled.exchange(enabled) != enabled) {
            Log("Performance HUD %s\n", enabled ? "on" : "off");
        }
    }

    void PerfHud::Toggle() {
        SetEnabled(!m_enabled.load());
    }

    void PerfHud::ReleaseGdi() {
        if (m_dc) {
            if (m_previousBitmap) {
                SelectObject(m_dc, m_previousBitmap);
            }
            if (m_previousFont) {
                SelectObject(m_dc, m_previousFont);
            }
            DeleteDC(m_dc);
        }
        if (m_bitmap) {
            DeleteObject(m_bitmap);
        }
        if (m_font) {
            DeleteObject(m_font);
        }
        m_dc = nullptr;
        m_bitmap = nullptr;
        m_font = nullptr;
        m_previousBitmap = m_previousFont = nullptr;
        m_bits = nullptr;
        m_bitmapWidth = m_bitmapHeight = 0;
        m_fontScale = 0;
    }

    void PerfHud::Render(const std::vector<HudLine>& lines,
                         const std::vector<float>& intervalsMs,
                         const std::vector<bool>& missed,
                         float targetMs,
                         float dpiScale) {
        if (lines.empty() && intervalsMs.empty()) {
            std::unique_lock lock(m_mutex);
            if (m_width || m_height) {
                m_width = m_height = 0;
                m_pixels.clear();
                m_version++;
            }
            return;
        }

        if (!m_dc) {
            m_dc = CreateCompatibleDC(nullptr);
            if (!m_dc) {
                return;
            }
        }
        if (!m_font || m_fontScale != dpiScale) {
            HFONT font = CreateFontW(-(int)std::lround(k_fontSize * dpiScale),
                                     0,
                                     0,
                                     0,
                                     FW_NORMAL,
                                     FALSE,
                                     FALSE,
                                     FALSE,
                                     DEFAULT_CHARSET,
                                     OUT_DEFAULT_PRECIS,
                                     CLIP_DEFAULT_PRECIS,
                                     ANTIALIASED_QUALITY,  // grayscale: the coverage becomes the alpha
                                     FIXED_PITCH | FF_MODERN,
                                     L"Consolas");
            if (!font) {
                return;
            }
            HGDIOBJ previous = SelectObject(m_dc, font);
            if (!m_previousFont) {
                m_previousFont = previous;
            }
            if (m_font) {
                DeleteObject(m_font);
            }
            m_font = font;
            m_fontScale = dpiScale;
        }

        TEXTMETRICW metrics{};
        GetTextMetricsW(m_dc, &metrics);
        const int lineHeight = metrics.tmHeight;
        const int padding = (int)std::lround(k_padding * dpiScale);

        std::vector<std::wstring> texts;
        int textWidth = 0;
        for (const auto& line : lines) {
            texts.push_back(xr::utf8_to_wide(line.text));
            SIZE size{};
            GetTextExtentPoint32W(m_dc, texts.back().c_str(), (int)texts.back().size(), &size);
            textWidth = std::max(textWidth, (int)size.cx);
        }
        const bool graph = !intervalsMs.empty();
        const int graphHeight = graph ? (int)k_graphLines * lineHeight : 0;
        const int contentWidth = std::max(textWidth, graph ? (int)std::lround(k_minGraphWidth * dpiScale) : 0);
        const uint32_t width = std::min<uint32_t>(contentWidth + 2 * padding, k_maxSize);
        const uint32_t height = std::min<uint32_t>(
            (uint32_t)(lines.size() * lineHeight + graphHeight + (graph && !lines.empty() ? padding : 0) + 2 * padding),
            k_maxSize);

        if (!m_bitmap || width != m_bitmapWidth || height != m_bitmapHeight) {
            BITMAPINFO info{};
            info.bmiHeader.biSize = sizeof(info.bmiHeader);
            info.bmiHeader.biWidth = (LONG)width;
            info.bmiHeader.biHeight = -(LONG)height;  // top-down
            info.bmiHeader.biPlanes = 1;
            info.bmiHeader.biBitCount = 32;
            info.bmiHeader.biCompression = BI_RGB;
            void* bits = nullptr;
            HBITMAP bitmap = CreateDIBSection(m_dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
            if (!bitmap) {
                return;
            }
            HGDIOBJ previous = SelectObject(m_dc, bitmap);
            if (!m_previousBitmap) {
                m_previousBitmap = previous;
            }
            if (m_bitmap) {
                DeleteObject(m_bitmap);
            }
            m_bitmap = bitmap;
            m_bits = static_cast<uint32_t*>(bits);
            m_bitmapWidth = width;
            m_bitmapHeight = height;
        }

        GdiFlush();
        memset(m_bits, 0, (size_t)width * height * 4);
        SetBkMode(m_dc, TRANSPARENT);
        int y = padding;
        for (size_t i = 0; i < lines.size(); i++) {
            SetTextColor(m_dc, toColorRef(lines[i].color));
            TextOutW(m_dc, padding, y, texts[i].c_str(), (int)texts[i].size());
            y += lineHeight;
        }

        if (graph) {
            if (!lines.empty()) {
                y += padding;
            }
            // One bar per frame, newest on the right; the scale tops out at twice the target frame time.
            const int graphWidth =
                std::min((int)width - 2 * padding, (int)std::lround(k_maxGraphWidth * dpiScale));
            const float scaleMs = std::max(targetMs, 1.f) * 2.f;
            const size_t count = std::min(intervalsMs.size(), (size_t)std::max(graphWidth, 1));
            const float barWidth = (float)graphWidth / std::max<size_t>(count, 1);
            HBRUSH good = CreateSolidBrush(RGB(80, 200, 120));
            HBRUSH bad = CreateSolidBrush(RGB(255, 80, 80));
            HBRUSH target = CreateSolidBrush(RGB(150, 150, 150));
            for (size_t i = 0; i < count; i++) {
                const size_t index = intervalsMs.size() - count + i;
                const float fraction = std::clamp(intervalsMs[index] / scaleMs, 0.f, 1.f);
                const int barHeight = std::max(1, (int)std::lround(fraction * graphHeight));
                RECT bar{padding + (LONG)std::lround(i * barWidth),
                         y + graphHeight - barHeight,
                         padding + (LONG)std::lround((i + 1) * barWidth),
                         y + graphHeight};
                if (bar.right <= bar.left) {
                    bar.right = bar.left + 1;
                }
                FillRect(m_dc, &bar, missed[index] ? bad : good);
            }
            const int targetY = y + graphHeight - (int)std::lround(graphHeight / 2.f);
            RECT targetLine{padding, targetY, padding + graphWidth, targetY + std::max(1, (int)std::lround(dpiScale))};
            FillRect(m_dc, &targetLine, target);
            DeleteObject(good);
            DeleteObject(bad);
            DeleteObject(target);
        }
        GdiFlush();

        // GDI leaves alpha alone: the coverage is the brightest channel (the background is black).
        const size_t count = (size_t)width * height;
        std::vector<uint32_t> pixels(count);
        for (size_t i = 0; i < count; i++) {
            const uint32_t p = m_bits[i] & 0xffffff;
            const uint32_t a = std::max({p & 0xff, (p >> 8) & 0xff, (p >> 16) & 0xff});
            pixels[i] = p | (a << 24);
        }

        std::unique_lock lock(m_mutex);
        m_pixels = std::move(pixels);
        m_width = width;
        m_height = height;
        m_version++;
    }

    bool PerfHud::GetBitmap(uint64_t& version, std::vector<uint32_t>& pixels, uint32_t& width, uint32_t& height) const {
        std::unique_lock lock(m_mutex);
        if (version == m_version) {
            return false;
        }
        version = m_version;
        pixels = m_pixels;
        width = m_width;
        height = m_height;
        return true;
    }

} // namespace phantomhmd

#endif
