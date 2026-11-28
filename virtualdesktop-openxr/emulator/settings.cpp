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

#include "settings.h"
#include "log.h"
#include "runtime.h"
#include "utils.h"

namespace phantomhmd {

    using namespace virtualdesktop_openxr;
    using namespace virtualdesktop_openxr::log;

    namespace {

        std::string ReadFile(const std::filesystem::path& path) {
            std::ifstream file(path, std::ios::binary);
            if (!file) {
                return {};
            }
            std::ostringstream contents;
            contents << file.rdbuf();
            return contents.str();
        }

        bool WriteFileAtomically(const std::filesystem::path& path, const std::string& contents) {
            const std::filesystem::path temporary = path.wstring() + L".tmp";
            {
                std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
                if (!file) {
                    return false;
                }
                file << contents;
                if (!file) {
                    return false;
                }
            }
            return MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
        }

    } // namespace

    Settings& Settings::Get() {
        static Settings instance;
        return instance;
    }

    std::filesystem::path Settings::GetFolder() const {
        return programData;
    }

    std::filesystem::path Settings::GetFilePath() const {
        return GetFolder() / L"settings.json";
    }

    void Settings::LoadLocked() {
        if (m_loaded) {
            return;
        }
        m_loaded = true;

        const std::string contents = ReadFile(GetFilePath());
        if (!contents.empty()) {
            m_root = cJSON_ParseWithLength(contents.c_str(), contents.size());
            if (!m_root || !cJSON_IsObject(m_root)) {
                ErrorLog("settings.json is not a JSON object; using defaults (it will be overwritten when settings are "
                         "saved)\n");
                cJSON_Delete(m_root);
                m_root = nullptr;
            }
        }
        if (!m_root) {
            m_root = cJSON_CreateObject();
        }
    }

    float Settings::GetNumber(const char* key, float defaultValue) {
        std::unique_lock lock(m_mutex);
        LoadLocked();
        const cJSON* item = cJSON_GetObjectItemCaseSensitive(m_root, key);
        if (cJSON_IsNumber(item)) {
            return (float)item->valuedouble;
        }
        if (cJSON_IsBool(item)) {
            return cJSON_IsTrue(item) ? 1.f : 0.f;
        }
        const auto value = utils::RegGetDword(HKEY_CURRENT_USER, StandaloneRegPrefix, key);
        return value ? (float)value.value() : defaultValue;
    }

    std::string Settings::GetString(const char* key, const std::string& defaultValue) {
        std::unique_lock lock(m_mutex);
        LoadLocked();
        const cJSON* item = cJSON_GetObjectItemCaseSensitive(m_root, key);
        if (cJSON_IsString(item) && item->valuestring) {
            return item->valuestring;
        }
        return defaultValue;
    }

    void Settings::SetNumber(const char* key, float value) {
        std::unique_lock lock(m_mutex);
        LoadLocked();
        cJSON* item = cJSON_GetObjectItemCaseSensitive(m_root, key);
        if (cJSON_IsNumber(item)) {
            if (item->valuedouble == (double)value) {
                return;
            }
            cJSON_SetNumberValue(item, (double)value);
        } else {
            cJSON_DeleteItemFromObjectCaseSensitive(m_root, key);
            cJSON_AddNumberToObject(m_root, key, (double)value);
        }
        m_dirty = true;
    }

    void Settings::SetString(const char* key, const std::string& value) {
        std::unique_lock lock(m_mutex);
        LoadLocked();
        const cJSON* item = cJSON_GetObjectItemCaseSensitive(m_root, key);
        if (cJSON_IsString(item) && item->valuestring && value == item->valuestring) {
            return;
        }
        cJSON_DeleteItemFromObjectCaseSensitive(m_root, key);
        cJSON_AddStringToObject(m_root, key, value.c_str());
        m_dirty = true;
    }

    std::string Settings::Serialize() {
        std::unique_lock lock(m_mutex);
        LoadLocked();
        char* text = m_root ? cJSON_Print(m_root) : nullptr;
        if (!text) {
            return "{}";
        }
        const std::string contents(text);
        cJSON_free(text);
        return contents;
    }

    void Settings::Save() {
        std::unique_lock lock(m_mutex);
        if (!m_dirty || !m_root) {
            return;
        }
        char* text = cJSON_Print(m_root);
        if (!text) {
            return;
        }
        const std::string contents = std::string(text) + "\n";
        cJSON_free(text);

        std::error_code ignored;
        std::filesystem::create_directories(GetFolder(), ignored);
        if (WriteFileAtomically(GetFilePath(), contents)) {
            m_dirty = false;
        } else {
            ErrorLog("Failed to write %s\n", GetFilePath().string().c_str());
        }
    }

} // namespace phantomhmd

#endif
