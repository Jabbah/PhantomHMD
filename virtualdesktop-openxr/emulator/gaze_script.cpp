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

#include "gaze_script.h"
#include "settings.h"

namespace phantomhmd {

    namespace {

        constexpr float k_degrees = 3.14159265358979f / 180.f;
        constexpr uint32_t k_maxPoints = 10000;

        constexpr char k_exampleScript[] = R"json({
  "description": "An example gaze script: the gaze replays these points. x is degrees to the right and y degrees up from the centre of the view. fixation_ms: how long the gaze stays on a point. saccade_ms (optional): how long the saccade to the point takes; left out, it follows the main sequence (21 ms + 2.2 ms/deg); 0 jumps. lost (optional): the gaze is lost while on the point (eg: a blink). loop (default true): start again after the last point. Copy this file to make your own and pick it in the settings panel; K while looking restarts the script.",
  "loop": true,
  "points": [
    {"x": 0, "y": 0, "fixation_ms": 1000},
    {"x": -25, "y": 0, "fixation_ms": 500},
    {"x": 25, "y": 0, "fixation_ms": 500},
    {"x": 0, "y": 15, "fixation_ms": 500},
    {"x": 0, "y": -15, "fixation_ms": 500},
    {"x": 0, "y": -15, "fixation_ms": 150, "saccade_ms": 0, "lost": true},
    {"x": -15, "y": -10, "fixation_ms": 300},
    {"x": 15, "y": 10, "fixation_ms": 300, "saccade_ms": 0},
    {"x": 5, "y": 2, "fixation_ms": 200},
    {"x": 0, "y": 0, "fixation_ms": 200}
  ]
}
)json";

        // Main sequence, as for the generated saccades (emulated_gaze.cpp).
        double mainSequenceSeconds(float fromX, float fromY, float toX, float toY) {
            return 0.021 + 0.0022 * (std::hypot(toX - fromX, toY - fromY) / k_degrees);
        }

        float minimumJerk(double tau) {
            const float t = (float)std::clamp(tau, 0.0, 1.0);
            return t * t * t * (10.f - 15.f * t + 6.f * t * t);
        }

        bool readNumber(const cJSON* object, const char* key, double& value) {
            const cJSON* item = cJSON_GetObjectItemCaseSensitive(object, key);
            if (!cJSON_IsNumber(item)) {
                return false;
            }
            value = item->valuedouble;
            return std::isfinite(value);
        }

    } // namespace

    std::optional<GazeScript> GazeScript::Load(const std::filesystem::path& path, std::string& error) {
        std::ifstream file(path, std::ios::binary);
        if (!file) {
            error = "cannot open " + path.filename().string();
            return {};
        }
        std::ostringstream contents;
        contents << file.rdbuf();
        const std::string text = contents.str();

        cJSON* root = cJSON_ParseWithLength(text.c_str(), text.size());
        const auto fail = [&](std::string reason) -> std::optional<GazeScript> {
            error = path.filename().string() + ": " + std::move(reason);
            cJSON_Delete(root);
            return {};
        };
        if (!cJSON_IsObject(root)) {
            return fail("not a JSON object");
        }

        GazeScript script;
        const cJSON* loop = cJSON_GetObjectItemCaseSensitive(root, "loop");
        script.m_loop = !cJSON_IsBool(loop) || cJSON_IsTrue(loop);

        const cJSON* points = cJSON_GetObjectItemCaseSensitive(root, "points");
        if (!cJSON_IsArray(points) || cJSON_GetArraySize(points) == 0) {
            return fail("no \"points\" array");
        }
        std::vector<bool> explicitSaccade;
        const cJSON* item = nullptr;
        cJSON_ArrayForEach(item, points) {
            const size_t index = script.m_points.size();
            if (index >= k_maxPoints) {
                return fail(fmt::format("more than {} points", k_maxPoints));
            }
            double x = 0, y = 0, fixation = 0;
            if (!cJSON_IsObject(item) || !readNumber(item, "x", x) || !readNumber(item, "y", y) ||
                !readNumber(item, "fixation_ms", fixation)) {
                return fail(fmt::format("point {} needs numbers x, y and fixation_ms", index + 1));
            }
            GazeScriptPoint point;
            point.x = (float)std::clamp(x, -80.0, 80.0) * k_degrees;
            point.y = (float)std::clamp(y, -80.0, 80.0) * k_degrees;
            point.fixationSeconds = std::clamp(fixation, 1.0, 3'600'000.0) / 1000.0;
            double saccade = 0;
            const bool hasSaccade = readNumber(item, "saccade_ms", saccade);
            point.saccadeSeconds = std::clamp(saccade, 0.0, 60'000.0) / 1000.0;
            point.lost = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(item, "lost"));
            script.m_points.push_back(point);
            explicitSaccade.push_back(hasSaccade);
        }
        cJSON_Delete(root);

        // Saccades without a given duration follow the main sequence, from the point before (the first point: from
        // the last when looping; it is never used otherwise).
        auto& p = script.m_points;
        const size_t n = p.size();
        for (size_t i = 0; i < n; i++) {
            if (i == 0 && !script.m_loop) {
                p[0].saccadeSeconds = 0;
            } else if (!explicitSaccade[i]) {
                const GazeScriptPoint& from = p[(i + n - 1) % n];
                p[i].saccadeSeconds = mainSequenceSeconds(from.x, from.y, p[i].x, p[i].y);
            }
        }
        return script;
    }

    double GazeScript::GetPassSeconds() const {
        double total = 0;
        for (const auto& point : m_points) {
            total += point.saccadeSeconds + point.fixationSeconds;
        }
        return total;
    }

    GazeScriptState GazeScript::AtPoint(uint32_t index, bool fixating) const {
        GazeScriptState state;
        state.point = index;
        state.x = m_points[index].x;
        state.y = m_points[index].y;
        state.valid = !(fixating && m_points[index].lost);
        return state;
    }

    GazeScriptState GazeScript::Evaluate(double seconds) const {
        if (m_points.empty()) {
            return {};
        }
        const uint32_t n = (uint32_t)m_points.size();

        // The timeline is one segment per point: the saccade to it, then the fixation on it. The script starts on the
        // first point as if its saccade had just ended (which, when not looping, takes no time).
        double t = std::max(seconds, 0.0) + m_points[0].saccadeSeconds;
        const double pass = GetPassSeconds();
        uint32_t passes = 0;
        if (t >= pass) {
            if (!m_loop) {
                GazeScriptState state = AtPoint(n - 1, true);
                state.finished = true;
                return state;
            }
            const double whole = std::floor(t / pass);
            passes = (uint32_t)std::min(whole, (double)UINT32_MAX);
            t -= whole * pass;
        }

        for (uint32_t i = 0; i < n; i++) {
            const GazeScriptPoint& point = m_points[i];
            if (t < point.saccadeSeconds) {
                // Moving to this point from the one before.
                const GazeScriptPoint& from = m_points[(i + n - 1) % n];
                const float s = minimumJerk(t / point.saccadeSeconds);
                GazeScriptState state = AtPoint(i, false);
                state.x = from.x + (point.x - from.x) * s;
                state.y = from.y + (point.y - from.y) * s;
                state.pass = passes;
                return state;
            }
            t -= point.saccadeSeconds;
            if (t < point.fixationSeconds) {
                GazeScriptState state = AtPoint(i, true);
                state.pass = passes;
                return state;
            }
            t -= point.fixationSeconds;
        }
        // Rounding at the very end of a pass.
        GazeScriptState state = AtPoint(n - 1, true);
        state.pass = passes;
        return state;
    }

    std::filesystem::path GetGazeScriptsFolder() {
        const std::filesystem::path folder = Settings::Get().GetFolder() / L"gaze_scripts";
        std::error_code error;
        if (!std::filesystem::exists(folder, error)) {
            std::filesystem::create_directories(folder, error);
            std::ofstream example(folder / L"example.json", std::ios::binary);
            example << k_exampleScript;
        }
        return folder;
    }

    std::vector<std::string> ListGazeScripts() {
        std::vector<std::string> names;
        std::error_code error;
        for (const auto& entry : std::filesystem::directory_iterator(GetGazeScriptsFolder(), error)) {
            if (entry.is_regular_file() && entry.path().extension() == L".json") {
                names.push_back(entry.path().filename().string());
            }
        }
        std::sort(names.begin(), names.end());
        return names;
    }

    std::filesystem::path ResolveGazeScript(const std::string& setting) {
        const std::filesystem::path path = std::filesystem::u8path(setting);
        if (path.is_absolute()) {
            return path;
        }
        return GetGazeScriptsFolder() / path;
    }

} // namespace phantomhmd

#endif
