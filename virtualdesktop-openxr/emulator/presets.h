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

// PhantomHMD headset presets: what the emulated headset reports to the app.
//
// - Built-in presets are approximations ("-like") of real headsets, from their published specs. They are good enough
//   to exercise an app's handling of different FOVs, resolutions and refresh rates, not to reproduce a headset exactly.
// - User presets are JSON files in %LOCALAPPDATA%\PhantomHMD\presets\. A user preset with the same name as a built-in
//   one replaces it. Fields left out take the "PhantomHMD default" preset's values. See README.md for the format.
// - The preset in use is the settings.json "preset" value. It is applied when the app creates its OpenXR system (in
//   practice: when the app next starts VR).

#ifdef PHANTOM_HMD

namespace phantomhmd {

    struct HeadsetPreset {
        std::string name;
        std::string description;

        // XrSystemProperties.
        std::string systemName;
        uint32_t vendorId{0};

        float refreshRate{72.f};
        // Recommended (stereo) resolution of each eye.
        uint32_t width{2496};
        uint32_t height{2688};
        // Each eye's FOV, in degrees, like XrFovf: left and down negative. [eye][left, right, up, down].
        float fovDegrees[2][4]{{-57.52f, 57.52f, 57.52f, -57.52f}, {-57.52f, 57.52f, 57.52f, -57.52f}};
        float ipdMillimeters{63.f};
        // Each eye's view is rotated outward by this much (canted displays).
        float cantDegrees{0.f};

        // Quad views: pixel density of the outer and inner views relative to the stereo resolution, and the inner
        // FOV as a fraction of the outer FOV's angle on each axis (fixed inset, and with foveated rendering).
        float outerDensity{0.5f};
        float innerDensity{1.f};
        float innerFovFraction{0.5f};
        float innerFovFractionFoveated{0.35f};

        // Where it came from (empty for a built-in preset).
        std::filesystem::path file;
    };

    // Built-in presets, then the user's presets (user presets replace built-ins with the same name). Reads the presets
    // folder each time.
    std::vector<HeadsetPreset> ListPresets();

    // The preset named in settings.json, or the default preset if there is no such preset.
    HeadsetPreset GetSelectedPreset();

    const char* GetDefaultPresetName();

    // The recommended sizes a preset gives the left eye's views (at 1x supersampling): stereo, quad views outer, and
    // quad views inner with a fixed and a foveated inset.
    struct PresetViewSizes {
        uint32_t stereo[2];
        uint32_t outer[2];
        uint32_t inner[2];
        uint32_t innerFoveated[2];
    };
    PresetViewSizes ComputeViewSizes(const HeadsetPreset& preset);

    // %LOCALAPPDATA%\PhantomHMD\presets. Created, with an example preset in it, if it doesn't exist.
    std::filesystem::path GetPresetsFolder();

} // namespace phantomhmd

#endif
