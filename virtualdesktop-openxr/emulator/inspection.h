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

// PhantomHMD inspection overlays: tools for finding where the inner (focus) views of a quad views app don't match its
// outer (context) views. They are drawn for the viewer only; the app never sees them.
//
// - Inset view (I while looking cycles it):
//     normal      the composited image (with the outline, when it is on);
//     tint        the inset is tinted, so its area shows even where it blends in;
//     flicker     alternates between the composited image and the outer view alone (upscaled), at inset_flicker_hz;
//                 whatever the inner views render differently (exposure, LOD, shadows, TAA) flickers;
//     difference  inside the inset, |inner - outer| times inset_diff_gain; outside it, the outer view dimmed.
//   Quad views sessions only.
// - Magnifier (M while looking: off, 2x, 4x, 8x): a point-sampled loupe at the cursor. In a quad views session, the
//   zoom is in viewer pixels per pixel of the composited image (which has the inner views' pixel density); in a stereo
//   session, per viewer pixel. It shows the area under the cursor, or around the nearest point of the inset's edge
//   (magnifier_at_edge).
//   While the magnifier is on, the emulated gaze is held (see emulated_gaze.h), so the inset stays put while the cursor
//   moves the loupe.
// - Gaze reticle (V while looking): where the emulated gaze is, on each eye pane.
//
// Settings (settings.json, see settings.h; read when the session is created, and editable live in the settings panel):
//   inset_view          0 normal, 1 tint, 2 flicker, 3 difference (default 0)
//   inset_flicker_hz    flicker cycles per second (default 2)
//   inset_diff_gain     difference gain (default 4)
//   magnifier           0 off, else the zoom: 2 to 8 (default 0)
//   magnifier_at_edge   1 to magnify the nearest point of the inset's edge (default 0)
//   gaze_reticle        1 to show the gaze reticle (default 1)

#ifdef PHANTOM_HMD

namespace phantomhmd {

    enum class InsetView : uint32_t { Normal, Tint, Flicker, Difference, Count };

    // Commands from the hotkeys (head_input.cpp), applied immediately.
    enum class InspectionCommand {
        CycleInsetView,
        CycleMagnifier,
        ToggleReticle,
    };

    struct InspectionConfig {
        InsetView insetView{InsetView::Normal};
        float flickerHz{2};
        float diffGain{4};
        uint32_t magnifier{0}; // 0 off, else the zoom (2 to 8)
        bool magnifierAtEdge{false};
        bool reticle{true};

        static InspectionConfig Load();
        // To settings.json (without saving the file).
        void Store() const;
    };

    // The live inspection settings. Any thread.
    class Inspection {
      public:
        void Start() {
            SetConfig(InspectionConfig::Load());
            const bool on = GetConfig().magnifier != 0;
            if (m_magnifierHandler) {
                m_magnifierHandler(on);
            }
        }

        InspectionConfig GetConfig() const;
        void SetConfig(const InspectionConfig& config);
        void OnCommand(InspectionCommand command);

        // Called (on the thread making the change, outside the lock) when the magnifier turns on or off. Set before
        // Start().
        void SetMagnifierHandler(std::function<void(bool on)> handler) {
            m_magnifierHandler = std::move(handler);
        }

        // A short description for the viewer's title ("" when nothing is on).
        std::string GetStatus() const;

        static const char* GetInsetViewName(InsetView view);

      private:
        void NotifyMagnifier(bool wasOn, bool isOn) const {
            if (wasOn != isOn && m_magnifierHandler) {
                m_magnifierHandler(isOn);
            }
        }

        mutable std::mutex m_mutex;
        InspectionConfig m_config;
        std::function<void(bool)> m_magnifierHandler;
    };

} // namespace phantomhmd

#endif
