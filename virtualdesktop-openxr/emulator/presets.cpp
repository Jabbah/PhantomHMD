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

#include "presets.h"
#include "settings.h"
#include "log.h"
#include "runtime.h"

namespace phantomhmd {

    using namespace virtualdesktop_openxr::log;

    namespace {

        constexpr char k_defaultPresetName[] = "PhantomHMD default";

        // An eye's FOV given for the left eye; the right eye is its mirror image.
        void setSymmetricEyes(HeadsetPreset& preset, float left, float right, float up, float down) {
            preset.fovDegrees[0][0] = left;
            preset.fovDegrees[0][1] = right;
            preset.fovDegrees[0][2] = up;
            preset.fovDegrees[0][3] = down;
            preset.fovDegrees[1][0] = -right;
            preset.fovDegrees[1][1] = -left;
            preset.fovDegrees[1][2] = up;
            preset.fovDegrees[1][3] = down;
        }

        // Approximations from published specs. The per-eye split of the FOV (inner/outer, up/down) is estimated, as
        // the vendors publish the combined FOV only.
        std::vector<HeadsetPreset> makeBuiltInPresets() {
            std::vector<HeadsetPreset> presets;

            {
                // What OVRNull reported before presets existed.
                HeadsetPreset preset;
                preset.name = k_defaultPresetName;
                preset.description = "OVRNull's defaults: 115 deg square per eye, 2496x2688, 72 Hz.";
                preset.systemName = "Emulated Device";
                presets.push_back(preset);
            }
            {
                HeadsetPreset preset;
                preset.name = "Varjo Aero-like";
                preset.description =
                    "Approximate. Spec: 2880x2720 per eye, 90 Hz, about 115 deg horizontal (combined).";
                preset.systemName = "PhantomHMD (Varjo Aero-like)";
                preset.refreshRate = 90.f;
                preset.width = 2880;
                preset.height = 2720;
                setSymmetricEyes(preset, -57.f, 45.f, 44.f, -48.f);
                presets.push_back(preset);
            }
            {
                HeadsetPreset preset;
                preset.name = "Varjo XR-4-like";
                preset.description = "Approximate. Spec: 3840x3744 per eye, 90 Hz, 120 x 105 deg (combined).";
                preset.systemName = "PhantomHMD (Varjo XR-4-like)";
                preset.refreshRate = 90.f;
                preset.width = 3840;
                preset.height = 3744;
                setSymmetricEyes(preset, -60.f, 46.f, 50.f, -55.f);
                presets.push_back(preset);
            }
            {
                HeadsetPreset preset;
                preset.name = "Quest Pro-like";
                preset.description = "Approximate. Spec: 1800x1920 per eye, 90 Hz, 106 x 96 deg (combined).";
                preset.systemName = "PhantomHMD (Quest Pro-like)";
                preset.vendorId = 0x2833;  // Oculus VR's USB vendor ID, which Meta's runtime reports.
                preset.refreshRate = 90.f;
                preset.width = 1800;
                preset.height = 1920;
                setSymmetricEyes(preset, -53.f, 42.f, 46.f, -50.f);
                presets.push_back(preset);
            }
            {
                HeadsetPreset preset;
                preset.name = "Generic 100 deg";
                preset.description = "Symmetric 100 x 100 deg per eye, 2000x2000, 90 Hz.";
                preset.systemName = "PhantomHMD (Generic 100 deg)";
                preset.refreshRate = 90.f;
                preset.width = 2000;
                preset.height = 2000;
                setSymmetricEyes(preset, -50.f, 50.f, 50.f, -50.f);
                presets.push_back(preset);
            }
            {
                // Exercises apps that assume parallel views.
                HeadsetPreset preset;
                preset.name = "Generic canted 10 deg";
                preset.description = "Each eye's view rotated 10 deg outward, 100 x 100 deg per eye, 2400x2400, 90 Hz.";
                preset.systemName = "PhantomHMD (Generic canted)";
                preset.refreshRate = 90.f;
                preset.width = 2400;
                preset.height = 2400;
                setSymmetricEyes(preset, -50.f, 50.f, 50.f, -50.f);
                preset.cantDegrees = 10.f;
                presets.push_back(preset);
            }

            return presets;
        }

        float getNumber(const cJSON* object, const char* key, float defaultValue) {
            const cJSON* item = cJSON_GetObjectItemCaseSensitive(object, key);
            return cJSON_IsNumber(item) ? (float)item->valuedouble : defaultValue;
        }

        std::string getString(const cJSON* object, const char* key, const std::string& defaultValue) {
            const cJSON* item = cJSON_GetObjectItemCaseSensitive(object, key);
            return cJSON_IsString(item) && item->valuestring ? item->valuestring : defaultValue;
        }

        bool readEyeFov(const cJSON* object, const char* key, float out[4]) {
            const cJSON* fov = cJSON_GetObjectItemCaseSensitive(object, key);
            if (!cJSON_IsObject(fov)) {
                return false;
            }
            out[0] = getNumber(fov, "left", out[0]);
            out[1] = getNumber(fov, "right", out[1]);
            out[2] = getNumber(fov, "up", out[2]);
            out[3] = getNumber(fov, "down", out[3]);
            return true;
        }

        // Keep a preset usable whatever the file says.
        void sanitize(HeadsetPreset& preset) {
            preset.refreshRate = std::clamp(preset.refreshRate, 30.f, 240.f);
            preset.width = std::clamp(preset.width, 64u, 16384u);
            preset.height = std::clamp(preset.height, 64u, 16384u);
            for (auto& eye : preset.fovDegrees) {
                eye[0] = std::clamp(eye[0], -85.f, 80.f);
                eye[1] = std::clamp(eye[1], eye[0] + 5.f, 85.f);
                eye[3] = std::clamp(eye[3], -85.f, 80.f);
                eye[2] = std::clamp(eye[2], eye[3] + 5.f, 85.f);
            }
            preset.ipdMillimeters = std::clamp(preset.ipdMillimeters, 40.f, 90.f);
            preset.cantDegrees = std::clamp(preset.cantDegrees, -30.f, 30.f);
            preset.outerDensity = std::clamp(preset.outerDensity, 0.1f, 4.f);
            preset.innerDensity = std::clamp(preset.innerDensity, 0.1f, 4.f);
            preset.innerFovFraction = std::clamp(preset.innerFovFraction, 0.1f, 1.f);
            preset.innerFovFractionFoveated = std::clamp(preset.innerFovFractionFoveated, 0.1f, 1.f);
            if (preset.systemName.empty()) {
                preset.systemName = "PhantomHMD";
            }
            preset.systemName.resize(std::min(preset.systemName.size(), (size_t)XR_MAX_SYSTEM_NAME_SIZE - 1));
        }

        std::optional<HeadsetPreset> loadPresetFile(const std::filesystem::path& path, const HeadsetPreset& base) {
            std::ifstream file(path, std::ios::binary);
            if (!file) {
                return {};
            }
            std::ostringstream contents;
            contents << file.rdbuf();
            const std::string text = contents.str();

            cJSON* root = cJSON_ParseWithLength(text.c_str(), text.size());
            if (!cJSON_IsObject(root)) {
                ErrorLog("Preset %s is not a JSON object\n", path.string().c_str());
                cJSON_Delete(root);
                return {};
            }

            HeadsetPreset preset = base;
            preset.file = path;
            preset.name = getString(root, "name", path.stem().string());
            preset.description = getString(root, "description", "");
            preset.systemName = getString(root, "system_name", "PhantomHMD (" + preset.name + ")");
            preset.vendorId = (uint32_t)getNumber(root, "vendor_id", 0.f);
            preset.refreshRate = getNumber(root, "refresh_rate", base.refreshRate);

            const cJSON* resolution = cJSON_GetObjectItemCaseSensitive(root, "resolution");
            if (cJSON_IsArray(resolution) && cJSON_GetArraySize(resolution) == 2) {
                preset.width = (uint32_t)cJSON_GetArrayItem(resolution, 0)->valuedouble;
                preset.height = (uint32_t)cJSON_GetArrayItem(resolution, 1)->valuedouble;
            }

            if (readEyeFov(root, "fov_left_eye", preset.fovDegrees[0])) {
                // The right eye is the mirror image unless given.
                if (!readEyeFov(root, "fov_right_eye", preset.fovDegrees[1])) {
                    setSymmetricEyes(preset,
                                     preset.fovDegrees[0][0],
                                     preset.fovDegrees[0][1],
                                     preset.fovDegrees[0][2],
                                     preset.fovDegrees[0][3]);
                }
            }

            preset.ipdMillimeters = getNumber(root, "ipd_mm", base.ipdMillimeters);
            preset.cantDegrees = getNumber(root, "cant_deg", base.cantDegrees);

            const cJSON* quad = cJSON_GetObjectItemCaseSensitive(root, "quad_views");
            if (cJSON_IsObject(quad)) {
                preset.outerDensity = getNumber(quad, "outer_density", base.outerDensity);
                preset.innerDensity = getNumber(quad, "inner_density", base.innerDensity);
                preset.innerFovFraction = getNumber(quad, "inner_fov_fraction", base.innerFovFraction);
                preset.innerFovFractionFoveated =
                    getNumber(quad, "inner_fov_fraction_foveated", base.innerFovFractionFoveated);
            }

            cJSON_Delete(root);
            sanitize(preset);
            return preset;
        }

        constexpr char k_examplePreset[] = R"json({
  "name": "Custom (example)",
  "description": "An example preset. Copy this file to make your own; fields left out take the default preset's values.",
  "system_name": "PhantomHMD (custom)",
  "vendor_id": 0,
  "refresh_rate": 90,
  "resolution": [2200, 2200],
  "fov_left_eye": { "left": -52, "right": 45, "up": 48, "down": -50 },
  "ipd_mm": 63,
  "cant_deg": 0,
  "quad_views": {
    "outer_density": 0.5,
    "inner_density": 1.0,
    "inner_fov_fraction": 0.5,
    "inner_fov_fraction_foveated": 0.35
  }
}
)json";

    } // namespace

    const char* GetDefaultPresetName() {
        return k_defaultPresetName;
    }

    PresetViewSizes ComputeViewSizes(const HeadsetPreset& preset) {
        constexpr float degrees = 3.14159265358979f / 180.f;
        const float* fov = preset.fovDegrees[0];
        const float fullX = std::tan(-fov[0] * degrees) + std::tan(fov[1] * degrees);
        const float fullY = std::tan(fov[2] * degrees) + std::tan(-fov[3] * degrees);
        // Like ovr_GetFovTextureSize(), then aligned to 4 like xrEnumerateViewConfigurationViews().
        auto size = [&](uint32_t out[2], float fraction, float density) {
            const float halfX = fraction * (fov[1] - fov[0]) / 2 * degrees;
            const float halfY = fraction * (fov[2] - fov[3]) / 2 * degrees;
            // A centred inset, moved inside the FOV like quad_views.cpp's makeInnerFov().
            const float centreX = std::clamp(0.f, fov[0] * degrees + halfX, fov[1] * degrees - halfX);
            const float centreY = std::clamp(0.f, fov[3] * degrees + halfY, fov[2] * degrees - halfY);
            const float tanX = std::tan(centreX + halfX) - std::tan(centreX - halfX);
            const float tanY = std::tan(centreY + halfY) - std::tan(centreY - halfY);
            out[0] = ((uint32_t)(preset.width * tanX / fullX * density) + 3) & ~3u;
            out[1] = ((uint32_t)(preset.height * tanY / fullY * density) + 3) & ~3u;
        };
        PresetViewSizes sizes{};
        size(sizes.stereo, 1.f, 1.f);
        size(sizes.outer, 1.f, preset.outerDensity);
        size(sizes.inner, preset.innerFovFraction, preset.innerDensity);
        size(sizes.innerFoveated, preset.innerFovFractionFoveated, preset.innerDensity);
        return sizes;
    }

    std::filesystem::path GetPresetsFolder() {
        const std::filesystem::path folder = Settings::Get().GetFolder() / L"presets";
        std::error_code error;
        if (!std::filesystem::exists(folder, error)) {
            std::filesystem::create_directories(folder, error);
            std::ofstream example(folder / L"example.json", std::ios::binary);
            example << k_examplePreset;
        }
        return folder;
    }

    std::vector<HeadsetPreset> ListPresets() {
        std::vector<HeadsetPreset> presets = makeBuiltInPresets();
        const HeadsetPreset base = presets.front();

        std::vector<std::filesystem::path> files;
        std::error_code error;
        for (const auto& entry : std::filesystem::directory_iterator(GetPresetsFolder(), error)) {
            if (entry.is_regular_file() && entry.path().extension() == L".json") {
                files.push_back(entry.path());
            }
        }
        std::sort(files.begin(), files.end());

        for (const auto& path : files) {
            auto preset = loadPresetFile(path, base);
            if (!preset) {
                continue;
            }
            auto existing = std::find_if(
                presets.begin(), presets.end(), [&](const HeadsetPreset& p) { return p.name == preset->name; });
            if (existing != presets.end()) {
                *existing = std::move(*preset);
            } else {
                presets.push_back(std::move(*preset));
            }
        }
        return presets;
    }

    HeadsetPreset GetSelectedPreset() {
        const std::string name = Settings::Get().GetString("preset", k_defaultPresetName);
        auto presets = ListPresets();
        for (auto& preset : presets) {
            if (preset.name == name) {
                return preset;
            }
        }
        if (name != k_defaultPresetName) {
            ErrorLog("Headset preset \"%s\" not found; using \"%s\"\n", name.c_str(), k_defaultPresetName);
        }
        return presets.front();
    }

} // namespace phantomhmd

namespace virtualdesktop_openxr {

    using namespace virtualdesktop_openxr::log;

    void OpenXrRuntime::applyHeadsetPreset() {
        m_headsetPreset = phantomhmd::GetSelectedPreset();
        const auto& preset = m_headsetPreset;

        constexpr float degrees = 3.14159265358979f / 180.f;
        float values[13];
        values[0] = preset.refreshRate;
        values[1] = (float)preset.width;
        values[2] = (float)preset.height;
        for (uint32_t eye = 0; eye < 2; eye++) {
            // OVR FOV tangents are positive towards each side.
            values[3 + eye * 4] = std::tan(-preset.fovDegrees[eye][0] * degrees);
            values[4 + eye * 4] = std::tan(preset.fovDegrees[eye][1] * degrees);
            values[5 + eye * 4] = std::tan(preset.fovDegrees[eye][2] * degrees);
            values[6 + eye * 4] = std::tan(-preset.fovDegrees[eye][3] * degrees);
        }
        values[11] = preset.ipdMillimeters / 1000.f;
        values[12] = preset.cantDegrees * degrees;
        if (!ovr_SetFloatArray(m_ovrSession, "PhantomHMD.Display", values, (unsigned int)std::size(values))) {
            ErrorLog("The OVR backend did not accept the headset preset (not OVRNull?)\n");
        }

        Log("Headset preset: %s%s (\"%s\"): %ux%u per eye at %.0f Hz, left eye FOV %.1f/%.1f/%.1f/%.1f deg, IPD %.1f "
            "mm, cant %.1f deg\n",
            preset.name.c_str(),
            preset.file.empty() ? "" : (" from " + preset.file.filename().string()).c_str(),
            preset.systemName.c_str(),
            preset.width,
            preset.height,
            preset.refreshRate,
            preset.fovDegrees[0][0],
            preset.fovDegrees[0][1],
            preset.fovDegrees[0][2],
            preset.fovDegrees[0][3],
            preset.ipdMillimeters,
            preset.cantDegrees);
    }

    void OpenXrRuntime::applyHeadsetPresetToHmdDesc(ovrHmdDesc& hmdInfo) const {
        sprintf_s(hmdInfo.ProductName, sizeof(hmdInfo.ProductName), "%s", m_headsetPreset.systemName.c_str());
        hmdInfo.VendorId = (short)m_headsetPreset.vendorId;
        // A different preset is a different device (initializeSystem() re-reads everything when the serial changes).
        sprintf_s(hmdInfo.SerialNumber, sizeof(hmdInfo.SerialNumber), "%.23s", m_headsetPreset.name.c_str());
    }

} // namespace virtualdesktop_openxr

#endif
