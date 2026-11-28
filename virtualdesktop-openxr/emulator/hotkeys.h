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

// PhantomHMD hotkeys: which key does what, configurable in settings.json and the settings panel.
//
// - Keys are identified by scan code (so they stay in the same place on any keyboard layout), plus k_keyExtended for
//   the extended keys (Right Ctrl, the arrows, Numpad Enter...). In settings.json they are names: the key's label on a
//   US keyboard ("W", "Numpad8", "RightCtrl", "F5"...), "0x" and the hex code for keys without a name, or "None".
// - Two kinds of hotkeys: the look key and the "any time" keys (numpad movement by default) work whenever the hooks
//   are installed and never reach the game; the others act only while a look key is held, so the game still gets those
//   keys the rest of the time.
// - A key does one thing: binding a key in the panel takes it away from the hotkey that had it.
// - The bindings in use are global (one session at a time), so any part of PhantomHMD can name them (eg: menus).

#ifdef PHANTOM_HMD

namespace phantomhmd {

    constexpr uint32_t k_keyExtended = 0x100;
    constexpr uint32_t k_keyCodeCount = 0x200;
    constexpr uint32_t k_keyEscape = 0x01;
    constexpr uint32_t k_keyLeftCtrl = 0x1D;

    enum class Hotkey : uint32_t {
        // Any time.
        Look,
        ForwardAlways,
        BackAlways,
        LeftAlways,
        RightAlways,
        UpAlways,
        DownAlways,
        RecentreAlways,
        // While looking. HeadInput relies on this order.
        Forward,
        Back,
        Left,
        Right,
        Up,
        Down,
        Recentre,
        Outline,
        Panel,
        Capture,
        PerfHud,
        InsetView,
        Magnifier,
        Reticle,
        GazeSource,
        GazeLost,
        GazeHold,
        GazeLatency,
        GazeNoise,
        GazeDropouts,
        GazeRestart,
        UiMode,
        ViewerLayout,
        ZoomIn,
        ZoomOut,
        ZoomReset,
        Count
    };

    constexpr uint32_t k_hotkeyCount = (uint32_t)Hotkey::Count;
    constexpr uint32_t k_firstWhileLooking = (uint32_t)Hotkey::Forward;

    inline bool IsWhileLooking(Hotkey hotkey) {
        return (uint32_t)hotkey >= k_firstWhileLooking;
    }

    // The mouse button that looks (held), besides the look key.
    enum class LookButton : uint32_t { None, Back, Forward, Middle, Count };

    struct HotkeyInfo {
        const char* setting;  // settings.json key
        const char* label;    // for the panel
        uint32_t defaultKey;
    };
    const HotkeyInfo& GetHotkeyInfo(Hotkey hotkey);

    struct HotkeyBindings {
        uint32_t keys[k_hotkeyCount]{};
        LookButton lookButton{LookButton::Back};

        static HotkeyBindings Defaults();
        // From settings.json (unknown names keep the default; the log says so).
        static HotkeyBindings Load();
        // To settings.json (without saving the file).
        void Store() const;

        // Binds the key (0 unbinds) and takes it away from any other hotkey. Returns that hotkey, or Count.
        Hotkey Assign(Hotkey hotkey, uint32_t key);
    };

    // The bindings in use. Any thread.
    HotkeyBindings GetActiveHotkeys();
    void SetActiveHotkeys(const HotkeyBindings& bindings);
    uint32_t GetActiveKey(Hotkey hotkey);
    LookButton GetActiveLookButton();

    // "W", "Numpad8", "0x5E", or "None" for 0.
    std::string GetKeyName(uint32_t key);
    // Case-insensitive; also takes "0x" hex codes and "None" (or empty) for no key.
    bool ParseKeyName(const std::string& name, uint32_t& key);
    // The key's label in the current keyboard layout, when it differs from the name (eg: "Z" for "Y" on German
    // keyboards). Empty otherwise.
    std::string GetKeyLayoutLabel(uint32_t key);

    const char* GetLookButtonName(LookButton button);
    bool ParseLookButtonName(const std::string& name, LookButton& button);

    // For menus and help text: "P while looking", "Numpad5", or "no key".
    std::string DescribeHotkey(Hotkey hotkey);

    // All bindings in one line, for the log.
    std::string DescribeActiveHotkeys();

} // namespace phantomhmd

#endif
