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

// PhantomHMD user settings: %LOCALAPPDATA%\PhantomHMD\settings.json, a flat JSON object.
//
// - Keys and units are the same as the DWORD values PhantomHMD read from HKCU\SOFTWARE\PhantomHMD before settings.json
//   existed (eg: gaze_latency in ms, gaze_noise in millidegrees), plus "preset" (the headset preset's name).
// - A key missing from settings.json falls back to that HKCU value, then to the built-in default. So existing registry
//   settings keep working until the settings panel saves a new value.
// - The file is read once per process, on first use. The settings panel writes it.

#ifdef PHANTOM_HMD

namespace phantomhmd {

    class Settings {
      public:
        static Settings& Get();

        // %LOCALAPPDATA%\PhantomHMD.
        std::filesystem::path GetFolder() const;
        std::filesystem::path GetFilePath() const;

        float GetNumber(const char* key, float defaultValue);
        std::string GetString(const char* key, const std::string& defaultValue);

        void SetNumber(const char* key, float value);
        void SetString(const char* key, const std::string& value);

        // Writes settings.json if anything changed since the last save.
        void Save();

        // The settings as JSON (including changes not saved yet).
        std::string Serialize();

      private:
        Settings() = default;
        void LoadLocked();

        std::mutex m_mutex;
        bool m_loaded{false};
        bool m_dirty{false};
        cJSON* m_root{nullptr};
    };

} // namespace phantomhmd

#endif
