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

#include "hotkeys.h"
#include "settings.h"

#include "log.h"

namespace phantomhmd {

    using namespace virtualdesktop_openxr::log;

    namespace {

        constexpr uint32_t E = k_keyExtended;

        const HotkeyInfo k_hotkeys[] = {
            {"key_look", "Look (hold)", E | 0x1D},
            {"key_forward_always", "Forward", 0x48},
            {"key_back_always", "Back", 0x50},
            {"key_left_always", "Left", 0x4B},
            {"key_right_always", "Right", 0x4D},
            {"key_up_always", "Up", 0x49},
            {"key_down_always", "Down", 0x51},
            {"key_recentre_always", "Recentre", 0x4C},
            {"key_forward", "Forward", 0x11},
            {"key_back", "Back", 0x1F},
            {"key_left", "Left", 0x1E},
            {"key_right", "Right", 0x20},
            {"key_up", "Up", 0x12},
            {"key_down", "Down", 0x10},
            {"key_recentre", "Recentre", 0x13},
            {"key_inset_outline", "Inset outline", 0x18},
            {"key_settings_panel", "Settings panel", 0x19},
            {"key_capture", "Capture", 0x2D},
            {"key_perf_hud", "Performance HUD", 0x23},
            {"key_inset_view", "Inset view", 0x17},
            {"key_magnifier", "Magnifier", 0x32},
            {"key_gaze_reticle", "Gaze reticle", 0x2F},
            {"key_gaze_source", "Gaze source", 0x22},
            {"key_gaze_lost", "Gaze lost", 0x26},
            {"key_gaze_hold", "Hold the gaze", 0x2E},
            {"key_gaze_latency", "Gaze latency", 0x14},
            {"key_gaze_noise", "Gaze noise", 0x31},
            {"key_gaze_dropouts", "Gaze dropouts", 0x30},
            {"key_gaze_restart", "Restart pattern/script", 0x25},
            {"key_ui_mode", "UI mode", 0x16},
            {"key_viewer_layout", "Viewer layout", 0x15},
            {"key_zoom_in", "Zoom in", 0x0D},
            {"key_zoom_out", "Zoom out", 0x0C},
            {"key_zoom_reset", "Reset zoom", 0x0B},
        };
        static_assert(std::size(k_hotkeys) == k_hotkeyCount);

        struct KeyName {
            uint32_t key;
            const char* name;
        };

        // Scan code set 1, named after the US layout.
        const KeyName k_keyNames[] = {
            {0x01, "Escape"},       {0x02, "1"},
            {0x03, "2"},            {0x04, "3"},
            {0x05, "4"},            {0x06, "5"},
            {0x07, "6"},            {0x08, "7"},
            {0x09, "8"},            {0x0A, "9"},
            {0x0B, "0"},            {0x0C, "Minus"},
            {0x0D, "Equals"},       {0x0E, "Backspace"},
            {0x0F, "Tab"},          {0x10, "Q"},
            {0x11, "W"},            {0x12, "E"},
            {0x13, "R"},            {0x14, "T"},
            {0x15, "Y"},            {0x16, "U"},
            {0x17, "I"},            {0x18, "O"},
            {0x19, "P"},            {0x1A, "LeftBracket"},
            {0x1B, "RightBracket"}, {0x1C, "Enter"},
            {0x1D, "LeftCtrl"},     {0x1E, "A"},
            {0x1F, "S"},            {0x20, "D"},
            {0x21, "F"},            {0x22, "G"},
            {0x23, "H"},            {0x24, "J"},
            {0x25, "K"},            {0x26, "L"},
            {0x27, "Semicolon"},    {0x28, "Apostrophe"},
            {0x29, "Grave"},        {0x2A, "LeftShift"},
            {0x2B, "Backslash"},    {0x2C, "Z"},
            {0x2D, "X"},            {0x2E, "C"},
            {0x2F, "V"},            {0x30, "B"},
            {0x31, "N"},            {0x32, "M"},
            {0x33, "Comma"},        {0x34, "Period"},
            {0x35, "Slash"},        {0x36, "RightShift"},
            {0x37, "NumpadMultiply"}, {0x38, "LeftAlt"},
            {0x39, "Space"},        {0x3A, "CapsLock"},
            {0x3B, "F1"},           {0x3C, "F2"},
            {0x3D, "F3"},           {0x3E, "F4"},
            {0x3F, "F5"},           {0x40, "F6"},
            {0x41, "F7"},           {0x42, "F8"},
            {0x43, "F9"},           {0x44, "F10"},
            {0x45, "Pause"},        {0x46, "ScrollLock"},
            {0x47, "Numpad7"},      {0x48, "Numpad8"},
            {0x49, "Numpad9"},      {0x4A, "NumpadSubtract"},
            {0x4B, "Numpad4"},      {0x4C, "Numpad5"},
            {0x4D, "Numpad6"},      {0x4E, "NumpadAdd"},
            {0x4F, "Numpad1"},      {0x50, "Numpad2"},
            {0x51, "Numpad3"},      {0x52, "Numpad0"},
            {0x53, "NumpadDecimal"}, {0x56, "IntlBackslash"},
            {0x57, "F11"},          {0x58, "F12"},
            {0x64, "F13"},          {0x65, "F14"},
            {0x66, "F15"},          {0x67, "F16"},
            {0x68, "F17"},          {0x69, "F18"},
            {0x6A, "F19"},          {0x6B, "F20"},
            {0x6C, "F21"},          {0x6D, "F22"},
            {0x6E, "F23"},          {0x76, "F24"},
            {E | 0x1C, "NumpadEnter"}, {E | 0x1D, "RightCtrl"},
            {E | 0x35, "NumpadDivide"}, {E | 0x37, "PrintScreen"},
            {E | 0x38, "RightAlt"}, {E | 0x45, "NumLock"},
            {E | 0x47, "Home"},     {E | 0x48, "Up"},
            {E | 0x49, "PageUp"},   {E | 0x4B, "Left"},
            {E | 0x4D, "Right"},    {E | 0x4F, "End"},
            {E | 0x50, "Down"},     {E | 0x51, "PageDown"},
            {E | 0x52, "Insert"},   {E | 0x53, "Delete"},
            {E | 0x5B, "LeftWin"},  {E | 0x5C, "RightWin"},
            {E | 0x5D, "Menu"},
        };

        const char* const k_lookButtonNames[] = {"None", "MouseBack", "MouseForward", "MouseMiddle"};
        static_assert(std::size(k_lookButtonNames) == (size_t)LookButton::Count);

        std::atomic<uint32_t> g_activeKeys[k_hotkeyCount];
        std::atomic<uint32_t> g_activeLookButton{(uint32_t)LookButton::Back};
        std::once_flag g_activeInit;

        void InitActive() {
            std::call_once(g_activeInit, [] {
                for (uint32_t i = 0; i < k_hotkeyCount; i++) {
                    g_activeKeys[i] = k_hotkeys[i].defaultKey;
                }
            });
        }

        bool EqualsNoCase(const std::string& a, const char* b) {
            return _stricmp(a.c_str(), b) == 0;
        }

    } // namespace

    const HotkeyInfo& GetHotkeyInfo(Hotkey hotkey) {
        return k_hotkeys[std::min((uint32_t)hotkey, k_hotkeyCount - 1)];
    }

    HotkeyBindings HotkeyBindings::Defaults() {
        HotkeyBindings bindings;
        for (uint32_t i = 0; i < k_hotkeyCount; i++) {
            bindings.keys[i] = k_hotkeys[i].defaultKey;
        }
        bindings.lookButton = LookButton::Back;
        return bindings;
    }

    HotkeyBindings HotkeyBindings::Load() {
        const HotkeyBindings defaults = Defaults();
        auto& settings = Settings::Get();
        HotkeyBindings loaded;
        bool fromFile[k_hotkeyCount]{};
        for (uint32_t i = 0; i < k_hotkeyCount; i++) {
            const std::string name = settings.GetString(k_hotkeys[i].setting, "\x01");
            if (name == "\x01") {
                continue;
            }
            uint32_t key = 0;
            if (ParseKeyName(name, key)) {
                loaded.keys[i] = key;
                fromFile[i] = true;
            } else {
                ErrorLog("Hotkeys: unknown key \"%s\" for %s, using %s\n",
                         name.c_str(),
                         k_hotkeys[i].setting,
                         GetKeyName(k_hotkeys[i].defaultKey).c_str());
            }
        }
        // Keys from the file first (on a clash, the first in table order keeps the key, so the any-time keys win),
        // then the defaults that are still free.
        HotkeyBindings result;
        for (uint32_t i = 0; i < k_hotkeyCount; i++) {
            if (!fromFile[i]) {
                continue;
            }
            result.keys[i] = loaded.keys[i];
            for (uint32_t j = 0; j < i && loaded.keys[i]; j++) {
                if (fromFile[j] && result.keys[j] == loaded.keys[i]) {
                    ErrorLog("Hotkeys: %s and %s are both %s; %s gets no key\n",
                             k_hotkeys[j].setting,
                             k_hotkeys[i].setting,
                             GetKeyName(loaded.keys[i]).c_str(),
                             k_hotkeys[i].setting);
                    result.keys[i] = 0;
                    break;
                }
            }
        }
        for (uint32_t i = 0; i < k_hotkeyCount; i++) {
            if (fromFile[i]) {
                continue;
            }
            const uint32_t key = defaults.keys[i];
            bool taken = false;
            for (uint32_t j = 0; j < k_hotkeyCount; j++) {
                taken |= fromFile[j] && result.keys[j] == key;
            }
            result.keys[i] = taken ? 0 : key;
        }

        const std::string button = settings.GetString("key_look_button", "MouseBack");
        if (!ParseLookButtonName(button, result.lookButton)) {
            ErrorLog("Hotkeys: unknown key_look_button \"%s\" (MouseBack, MouseForward, MouseMiddle or None)\n",
                     button.c_str());
            result.lookButton = LookButton::Back;
        }
        return result;
    }

    void HotkeyBindings::Store() const {
        auto& settings = Settings::Get();
        for (uint32_t i = 0; i < k_hotkeyCount; i++) {
            settings.SetString(k_hotkeys[i].setting, GetKeyName(keys[i]));
        }
        settings.SetString("key_look_button", GetLookButtonName(lookButton));
    }

    Hotkey HotkeyBindings::Assign(Hotkey hotkey, uint32_t key) {
        Hotkey lost = Hotkey::Count;
        if (key) {
            for (uint32_t i = 0; i < k_hotkeyCount; i++) {
                if (i != (uint32_t)hotkey && keys[i] == key) {
                    keys[i] = 0;
                    lost = (Hotkey)i;
                }
            }
        }
        keys[(uint32_t)hotkey] = key;
        return lost;
    }

    HotkeyBindings GetActiveHotkeys() {
        InitActive();
        HotkeyBindings bindings;
        for (uint32_t i = 0; i < k_hotkeyCount; i++) {
            bindings.keys[i] = g_activeKeys[i];
        }
        bindings.lookButton = (LookButton)g_activeLookButton.load();
        return bindings;
    }

    void SetActiveHotkeys(const HotkeyBindings& bindings) {
        InitActive();
        for (uint32_t i = 0; i < k_hotkeyCount; i++) {
            g_activeKeys[i] = bindings.keys[i];
        }
        g_activeLookButton = (uint32_t)bindings.lookButton;
    }

    uint32_t GetActiveKey(Hotkey hotkey) {
        InitActive();
        return g_activeKeys[std::min((uint32_t)hotkey, k_hotkeyCount - 1)];
    }

    LookButton GetActiveLookButton() {
        return (LookButton)g_activeLookButton.load();
    }

    std::string GetKeyName(uint32_t key) {
        if (!key) {
            return "None";
        }
        for (const auto& entry : k_keyNames) {
            if (entry.key == key) {
                return entry.name;
            }
        }
        return fmt::format("0x{:X}", key);
    }

    bool ParseKeyName(const std::string& name, uint32_t& key) {
        if (name.empty() || EqualsNoCase(name, "None")) {
            key = 0;
            return true;
        }
        for (const auto& entry : k_keyNames) {
            if (EqualsNoCase(name, entry.name)) {
                key = entry.key;
                return true;
            }
        }
        if (name.size() > 2 && name[0] == '0' && (name[1] == 'x' || name[1] == 'X')) {
            char* end = nullptr;
            const unsigned long value = strtoul(name.c_str() + 2, &end, 16);
            if (end && !*end && value > 0 && value < k_keyCodeCount) {
                key = (uint32_t)value;
                return true;
            }
        }
        return false;
    }

    std::string GetKeyLayoutLabel(uint32_t key) {
        const std::string name = GetKeyName(key);
        // Only the letter and digit keys move around between layouts.
        if (!key || name.size() != 1) {
            return {};
        }
        const UINT vk = MapVirtualKeyW(key & 0xFF, MAPVK_VSC_TO_VK);
        const UINT character = MapVirtualKeyW(vk, MAPVK_VK_TO_CHAR) & 0x7FFFFFFF;
        if (!character || character > 0xFFFF) {
            return {};
        }
        const std::string label = xr::wide_to_utf8(std::wstring(1, (wchar_t)towupper((wint_t)character)));
        return EqualsNoCase(label, name.c_str()) ? std::string() : label;
    }

    const char* GetLookButtonName(LookButton button) {
        return k_lookButtonNames[std::min((uint32_t)button, (uint32_t)LookButton::Count - 1)];
    }

    bool ParseLookButtonName(const std::string& name, LookButton& button) {
        for (uint32_t i = 0; i < (uint32_t)LookButton::Count; i++) {
            if (EqualsNoCase(name, k_lookButtonNames[i])) {
                button = (LookButton)i;
                return true;
            }
        }
        return false;
    }

    std::string DescribeHotkey(Hotkey hotkey) {
        const uint32_t key = GetActiveKey(hotkey);
        if (!key) {
            return "no key";
        }
        return IsWhileLooking(hotkey) ? GetKeyName(key) + " while looking" : GetKeyName(key);
    }

    std::string DescribeActiveHotkeys() {
        const HotkeyBindings bindings = GetActiveHotkeys();
        std::string text = fmt::format("look {} / {}; any time:", GetKeyName(bindings.keys[0]),
                                       GetLookButtonName(bindings.lookButton));
        for (uint32_t i = 1; i < k_hotkeyCount; i++) {
            if (i == k_firstWhileLooking) {
                text += "; while looking:";
            }
            text += fmt::format(" {} {}", k_hotkeys[i].setting + 4, GetKeyName(bindings.keys[i]));
        }
        return text;
    }

} // namespace phantomhmd

#endif
