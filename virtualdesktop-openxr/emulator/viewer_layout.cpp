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

#include "viewer_layout.h"
#include "log.h"
#include "settings.h"

namespace phantomhmd {

    using namespace virtualdesktop_openxr::log;

    namespace {
        constexpr const char* k_layoutNames[] = {"both", "stacked", "left", "right"};
        constexpr const char* k_layoutDescriptions[] = {
            "Both eyes side by side", "Both eyes stacked", "Left eye", "Right eye"};
        static_assert(std::size(k_layoutNames) == (size_t)ViewerLayout::Count);
        static_assert(std::size(k_layoutDescriptions) == (size_t)ViewerLayout::Count);

        float clampZoom(float zoom) {
            if (!std::isfinite(zoom)) {
                return 1.f;
            }
            zoom = std::clamp(zoom, k_viewerMinZoom, k_viewerMaxZoom);
            // Snap to the steps' values (and 1x) when within a hair, so stepping back and forth lands on them.
            const float steps = std::round(4.f * std::log2(zoom));
            const float snapped = std::exp2(steps / 4.f);
            return std::abs(snapped - zoom) < 0.002f ? snapped : zoom;
        }
    } // namespace

    const char* GetViewerLayoutName(ViewerLayout layout) {
        return k_layoutNames[std::min((size_t)layout, std::size(k_layoutNames) - 1)];
    }

    const char* DescribeViewerLayout(ViewerLayout layout) {
        return k_layoutDescriptions[std::min((size_t)layout, std::size(k_layoutDescriptions) - 1)];
    }

    ViewerPanes ViewerPanes::Make(
        float clientWidth, float clientHeight, ViewerLayout layout, float zoom, const XrFovf fov[2]) {
        ViewerPanes result;
        if (clientWidth <= 0 || clientHeight <= 0) {
            return result;
        }
        zoom = std::max(zoom, 1.f);

        // The panes fill the largest box of the layout's aspect ratio that fits in the client area, centred (black
        // bars around it). One eye's aspect ratio is its FOV's, as the image is linear in tangent space.
        const XrFovf& f0 = fov[layout == ViewerLayout::RightEye ? 1 : 0];
        const float tanWidth = std::tan(f0.angleRight) - std::tan(f0.angleLeft);
        const float tanHeight = std::tan(f0.angleUp) - std::tan(f0.angleDown);
        const float eyeAspect = tanWidth > 0 && tanHeight > 0 ? tanWidth / tanHeight : 1.f;
        const float aspect = GetViewerAspect(layout, eyeAspect);
        // Whole pixels (and an even split for two panes), so a mirror image of the pane's size is drawn 1:1.
        const uint32_t splitX = layout == ViewerLayout::SideBySide ? 2 : 1;
        const uint32_t splitY = layout == ViewerLayout::Stacked ? 2 : 1;
        float boxWidth = clientWidth, boxHeight = clientWidth / aspect;
        if (boxHeight > clientHeight) {
            boxHeight = clientHeight;
            boxWidth = clientHeight * aspect;
        }
        const float paneWidth = std::max(1.f, std::floor(boxWidth / splitX + 0.001f));
        const float paneHeight = std::max(1.f, std::floor(boxHeight / splitY + 0.001f));
        const float x0 = std::floor((clientWidth - paneWidth * splitX) / 2);
        const float y0 = std::floor((clientHeight - paneHeight * splitY) / 2);

        switch (layout) {
        default:
        case ViewerLayout::SideBySide:
            result.count = 2;
            for (uint32_t eye = 0; eye < 2; eye++) {
                result.panes[eye] = {eye, x0 + eye * paneWidth, y0, paneWidth, paneHeight};
            }
            break;
        case ViewerLayout::Stacked:
            result.count = 2;
            for (uint32_t eye = 0; eye < 2; eye++) {
                result.panes[eye] = {eye, x0, y0 + eye * paneHeight, paneWidth, paneHeight};
            }
            break;
        case ViewerLayout::LeftEye:
        case ViewerLayout::RightEye:
            result.count = 1;
            result.panes[0] = {layout == ViewerLayout::LeftEye ? 0u : 1u, x0, y0, paneWidth, paneHeight};
            break;
        }
        // Each pane's cell: the part of the client area it may grow into when zoomed in (split between the panes).
        const auto getCell = [&](uint32_t i, float& cellX0, float& cellY0, float& cellX1, float& cellY1) {
            cellX0 = 0, cellY0 = 0, cellX1 = clientWidth, cellY1 = clientHeight;
            if (layout == ViewerLayout::SideBySide) {
                (i == 0 ? cellX1 : cellX0) = x0 + paneWidth;
            } else if (layout == ViewerLayout::Stacked) {
                (i == 0 ? cellY1 : cellY0) = y0 + paneHeight;
            }
        };

        for (uint32_t i = 0; i < result.count; i++) {
            ViewerPane& pane = result.panes[i];
            const XrFovf& f = fov[pane.eye];
            const float left = std::tan(f.angleLeft), right = std::tan(f.angleRight);
            const float up = std::tan(f.angleUp), down = std::tan(f.angleDown);
            // Zoomed in, the eye's whole image is zoom times the 1x pane, about the same centre (the eye's image
            // centre stays where it was). The pane is the part of it inside its cell: at 1x the 1x pane itself;
            // zoomed in, it grows into the black bars, up to the cell or the image's edges.
            const float centreX = pane.x + pane.width / 2, centreY = pane.y + pane.height / 2;
            const float imageWidth = pane.width * zoom, imageHeight = pane.height * zoom;
            float cellX0, cellY0, cellX1, cellY1;
            getCell(i, cellX0, cellY0, cellX1, cellY1);
            const float px0 = std::max(cellX0, std::ceil(centreX - imageWidth / 2 - 0.001f));
            const float py0 = std::max(cellY0, std::ceil(centreY - imageHeight / 2 - 0.001f));
            const float px1 = std::max(px0 + 1, std::min(cellX1, std::floor(centreX + imageWidth / 2 + 0.001f)));
            const float py1 = std::max(py0 + 1, std::min(cellY1, std::floor(centreY + imageHeight / 2 + 0.001f)));
            // Pixel -> tangent, linear: the image's left edge is at centreX - imageWidth / 2.
            const float imageX0 = centreX - imageWidth / 2, imageY0 = centreY - imageHeight / 2;
            pane.x = px0;
            pane.y = py0;
            pane.width = px1 - px0;
            pane.height = py1 - py0;
            pane.left = left + (px0 - imageX0) / imageWidth * (right - left);
            pane.right = left + (px1 - imageX0) / imageWidth * (right - left);
            pane.up = up - (py0 - imageY0) / imageHeight * (up - down);
            pane.down = up - (py1 - imageY0) / imageHeight * (up - down);
        }
        return result;
    }

    ViewerPanes ViewerPanes::Make(float clientWidth, float clientHeight, const XrFovf fov[2]) {
        const ViewerView& view = ViewerView::Get();
        return Make(clientWidth, clientHeight, view.GetLayout(), view.GetZoom(), fov);
    }

    const ViewerPane* ViewerPanes::At(float px, float py) const {
        for (uint32_t i = 0; i < count; i++) {
            if (panes[i].Contains(px, py)) {
                return &panes[i];
            }
        }
        return nullptr;
    }

    const ViewerPane* ViewerPanes::ForEye(uint32_t eye) const {
        for (uint32_t i = 0; i < count; i++) {
            if (panes[i].eye == eye) {
                return &panes[i];
            }
        }
        return nullptr;
    }

    float GetViewerAspect(ViewerLayout layout, float eyeAspect) {
        switch (layout) {
        case ViewerLayout::Stacked:
            return eyeAspect / 2;
        case ViewerLayout::LeftEye:
        case ViewerLayout::RightEye:
            return eyeAspect;
        default:
            return 2 * eyeAspect;
        }
    }

    ViewerView& ViewerView::Get() {
        static ViewerView instance;
        return instance;
    }

    void ViewerView::Load() {
        auto& settings = Settings::Get();
        const std::string name = settings.GetString("viewer_layout", k_layoutNames[0]);
        ViewerLayout layout = ViewerLayout::SideBySide;
        bool known = false;
        for (uint32_t i = 0; i < (uint32_t)ViewerLayout::Count; i++) {
            if (!_stricmp(name.c_str(), k_layoutNames[i])) {
                layout = (ViewerLayout)i;
                known = true;
            }
        }
        if (!known) {
            Log("Unknown viewer_layout \"%s\": using \"%s\"\n", name.c_str(), k_layoutNames[0]);
        }
        m_layout = layout;
        m_zoom = clampZoom(settings.GetNumber("viewer_zoom", 1.f));
        Log("Viewer layout: %s, zoom %.2fx\n", GetViewerLayoutName(m_layout), m_zoom.load());
    }

    void ViewerView::SetLayout(ViewerLayout layout) {
        if (layout >= ViewerLayout::Count || m_layout.exchange(layout) == layout) {
            return;
        }
        Settings::Get().SetString("viewer_layout", GetViewerLayoutName(layout));
        Settings::Get().Save();
        Log("Viewer layout: %s\n", GetViewerLayoutName(layout));
    }

    void ViewerView::CycleLayout() {
        SetLayout((ViewerLayout)(((uint32_t)m_layout.load() + 1) % (uint32_t)ViewerLayout::Count));
    }

    void ViewerView::SetZoom(float zoom, bool saveNow) {
        zoom = clampZoom(zoom);
        if (m_zoom.exchange(zoom) == zoom) {
            return;
        }
        SaveZoom(saveNow);
    }

    void ViewerView::ZoomBy(float steps) {
        SetZoom(m_zoom * std::exp2(steps / 4.f));
    }

    void ViewerView::ResetZoom() {
        SetZoom(1.f);
    }

    void ViewerView::SaveZoom(bool saveNow) {
        Settings::Get().SetNumber("viewer_zoom", m_zoom);
        if (saveNow) {
            Settings::Get().Save();
            Log("Viewer zoom: %.2fx\n", m_zoom.load());
        }
    }

    std::string ViewerView::GetStatus() const {
        const ViewerLayout layout = m_layout;
        const float zoom = m_zoom;
        std::string status;
        if (layout == ViewerLayout::Stacked) {
            status = "Stacked";
        } else if (layout == ViewerLayout::LeftEye) {
            status = "Left eye";
        } else if (layout == ViewerLayout::RightEye) {
            status = "Right eye";
        }
        if (zoom > 1.f) {
            status += fmt::format("{}{:.1f}x", status.empty() ? "Zoom " : " ", zoom);
        }
        return status;
    }

} // namespace phantomhmd

#endif // PHANTOM_HMD
