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

#include "inspection.h"

#include "log.h"
#include "settings.h"

namespace phantomhmd {

    using namespace virtualdesktop_openxr::log;

    namespace {

        constexpr uint32_t k_magnifierSteps[] = {0, 2, 4, 8};

        void clampConfig(InspectionConfig& config) {
            if ((uint32_t)config.insetView >= (uint32_t)InsetView::Count) {
                config.insetView = InsetView::Normal;
            }
            config.flickerHz = std::clamp(config.flickerHz, 0.25f, 15.f);
            config.diffGain = std::clamp(config.diffGain, 1.f, 64.f);
            if (config.magnifier) {
                config.magnifier = std::clamp(config.magnifier, 2u, 8u);
            }
        }

    } // namespace

    InspectionConfig InspectionConfig::Load() {
        auto& settings = Settings::Get();
        InspectionConfig config;
        config.insetView = (InsetView)(uint32_t)std::max(0.f, settings.GetNumber("inset_view", 0.f));
        config.flickerHz = settings.GetNumber("inset_flicker_hz", 2.f);
        config.diffGain = settings.GetNumber("inset_diff_gain", 4.f);
        config.magnifier = (uint32_t)std::max(0.f, settings.GetNumber("magnifier", 0.f));
        config.magnifierAtEdge = settings.GetNumber("magnifier_at_edge", 0.f) != 0.f;
        config.reticle = settings.GetNumber("gaze_reticle", 1.f) != 0.f;
        clampConfig(config);
        return config;
    }

    void InspectionConfig::Store() const {
        auto& settings = Settings::Get();
        settings.SetNumber("inset_view", (float)(uint32_t)insetView);
        settings.SetNumber("inset_flicker_hz", std::round(flickerHz * 4.f) / 4.f);
        settings.SetNumber("inset_diff_gain", std::round(diffGain));
        settings.SetNumber("magnifier", (float)magnifier);
        settings.SetNumber("magnifier_at_edge", magnifierAtEdge ? 1.f : 0.f);
        settings.SetNumber("gaze_reticle", reticle ? 1.f : 0.f);
    }

    InspectionConfig Inspection::GetConfig() const {
        std::unique_lock lock(m_mutex);
        return m_config;
    }

    void Inspection::SetConfig(const InspectionConfig& config) {
        bool wasOn, isOn;
        {
            std::unique_lock lock(m_mutex);
            wasOn = m_config.magnifier != 0;
            m_config = config;
            clampConfig(m_config);
            isOn = m_config.magnifier != 0;
        }
        NotifyMagnifier(wasOn, isOn);
    }

    void Inspection::OnCommand(InspectionCommand command) {
        std::unique_lock lock(m_mutex);
        const bool wasOn = m_config.magnifier != 0;
        switch (command) {
        case InspectionCommand::CycleInsetView:
            m_config.insetView = (InsetView)(((uint32_t)m_config.insetView + 1) % (uint32_t)InsetView::Count);
            Log("Inspection: inset view %s\n", GetInsetViewName(m_config.insetView));
            break;

        case InspectionCommand::CycleMagnifier: {
            size_t next = 1;
            for (size_t i = 0; i < std::size(k_magnifierSteps); i++) {
                if (k_magnifierSteps[i] == m_config.magnifier) {
                    next = (i + 1) % std::size(k_magnifierSteps);
                }
            }
            m_config.magnifier = k_magnifierSteps[next];
            Log("Inspection: magnifier %s\n", m_config.magnifier ? fmt::format("{}x", m_config.magnifier).c_str() : "off");
            break;
        }

        case InspectionCommand::ToggleReticle:
            m_config.reticle = !m_config.reticle;
            Log("Inspection: gaze reticle %s\n", m_config.reticle ? "on" : "off");
            break;
        }
        const bool isOn = m_config.magnifier != 0;
        lock.unlock();
        NotifyMagnifier(wasOn, isOn);
    }

    std::string Inspection::GetStatus() const {
        const InspectionConfig config = GetConfig();
        std::string status;
        switch (config.insetView) {
        case InsetView::Tint:
            status = "inset tint";
            break;
        case InsetView::Flicker:
            status = fmt::format("inset flicker {:g} Hz", config.flickerHz);
            break;
        case InsetView::Difference:
            status = fmt::format("inset difference x{:g}", config.diffGain);
            break;
        default:
            break;
        }
        if (config.magnifier) {
            status += fmt::format("{}magnifier {}x{}",
                                  status.empty() ? "" : ", ",
                                  config.magnifier,
                                  config.magnifierAtEdge ? " (edge)" : "");
        }
        return status;
    }

    const char* Inspection::GetInsetViewName(InsetView view) {
        switch (view) {
        case InsetView::Tint:
            return "tint";
        case InsetView::Flicker:
            return "flicker";
        case InsetView::Difference:
            return "difference";
        default:
            return "normal";
        }
    }

} // namespace phantomhmd

#endif
