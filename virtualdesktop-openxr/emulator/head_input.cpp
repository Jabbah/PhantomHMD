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

#include "head_input.h"
#include "ui_mode.h"

#include "log.h"
#include "runtime.h"
#include "utils.h"

namespace phantomhmd {

    using namespace virtualdesktop_openxr;
    using namespace virtualdesktop_openxr::log;

    namespace {

        constexpr float k_pi = 3.14159265358979f;
        constexpr float k_pitchLimit = 89.f * k_pi / 180.f;

        // If the cursor is this close to the edge of its monitor when looking starts, it is moved to the centre of the
        // monitor for the duration of the look (and put back after), so movement towards that edge is not clipped.
        constexpr LONG k_edgeMargin = 32;

        float GetSetting(const char* name, float defaultValue) {
            return Settings::Get().GetNumber(name, defaultValue);
        }

        // Raw Input filtering. The low-level mouse hook keeps mouse messages from the game, but Raw Input (WM_INPUT)
        // is still delivered for events the hook swallows. We are inside the game's process, so we filter what the
        // game reads back through GetRawInputData()/GetRawInputBuffer() instead.
        std::atomic<bool> g_filterRawMouse{false};
        // Keep filtering briefly after looking ends, for events that were queued while looking.
        std::atomic<LONGLONG> g_filterRawMouseUntil{0};
        // The look button's Raw Input flags, which never reach the game.
        std::atomic<USHORT> g_lookButtonRawFlags{RI_MOUSE_BUTTON_4_DOWN | RI_MOUSE_BUTTON_4_UP};

        // The mouse button index used in OnMouse (0 left, 1 right, 2 middle, 3 back, 4 forward), or -1.
        int GetLookButtonIndex(LookButton button) {
            switch (button) {
            case LookButton::Back:
                return 3;
            case LookButton::Forward:
                return 4;
            case LookButton::Middle:
                return 2;
            default:
                return -1;
            }
        }

        USHORT GetLookButtonRawFlags(LookButton button) {
            switch (button) {
            case LookButton::Back:
                return RI_MOUSE_BUTTON_4_DOWN | RI_MOUSE_BUTTON_4_UP;
            case LookButton::Forward:
                return RI_MOUSE_BUTTON_5_DOWN | RI_MOUSE_BUTTON_5_UP;
            case LookButton::Middle:
                return RI_MOUSE_MIDDLE_BUTTON_DOWN | RI_MOUSE_MIDDLE_BUTTON_UP;
            default:
                return 0;
            }
        }

        void FilterRawMouse(RAWINPUT* input) {
            if (input->header.dwType != RIM_TYPEMOUSE) {
                return;
            }
            RAWMOUSE& mouse = input->data.mouse;

            // The look button never reaches the game.
            mouse.usButtonFlags &= (USHORT)~g_lookButtonRawFlags.load();

            bool filter = g_filterRawMouse;
            if (!filter) {
                LARGE_INTEGER now{};
                QueryPerformanceCounter(&now);
                filter = now.QuadPart < g_filterRawMouseUntil;
            }
            if (filter) {
                if (!(mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) {
                    mouse.lLastX = mouse.lLastY = 0;
                }
                // Drop presses and the wheel, keep releases so no button gets stuck down in the game.
                mouse.usButtonFlags &= RI_MOUSE_LEFT_BUTTON_UP | RI_MOUSE_RIGHT_BUTTON_UP |
                                       RI_MOUSE_MIDDLE_BUTTON_UP | RI_MOUSE_BUTTON_5_UP;
            }
            if (!(mouse.usButtonFlags & (RI_MOUSE_WHEEL | RI_MOUSE_HWHEEL))) {
                mouse.usButtonData = 0;
            }
        }

        DEFINE_DETOUR_FUNCTION(UINT,
                               GetRawInputData,
                               HRAWINPUT rawInput,
                               UINT command,
                               LPVOID data,
                               PUINT size,
                               UINT headerSize) {
            const UINT result = original_GetRawInputData(rawInput, command, data, size, headerSize);
            if (command == RID_INPUT && data && result != (UINT)-1 && result >= sizeof(RAWINPUTHEADER)) {
                FilterRawMouse(static_cast<RAWINPUT*>(data));
            }
            return result;
        }

        // NEXTRAWINPUTBLOCK() needs it and the Windows headers we include don't define it.
        using QWORD = unsigned __int64;

        DEFINE_DETOUR_FUNCTION(UINT, GetRawInputBuffer, PRAWINPUT data, PUINT size, UINT headerSize) {
            const UINT count = original_GetRawInputBuffer(data, size, headerSize);
            if (data && count != (UINT)-1) {
                PRAWINPUT input = data;
                for (UINT i = 0; i < count; i++) {
                    FilterRawMouse(input);
                    input = NEXTRAWINPUTBLOCK(input);
                }
            }
            return count;
        }

    } // namespace

    std::atomic<HeadInput*> HeadInput::s_instance{nullptr};

    HeadConfig HeadConfig::Load() {
        HeadConfig config;
        config.sensitivity = std::clamp(GetSetting("look_sensitivity", 150.f), 1.f, 5000.f);
        config.invertY = GetSetting("look_invert_y", 0.f) != 0.f;
        config.moveSpeed = std::clamp(GetSetting("move_speed", 500.f), 1.f, 20000.f);
        config.insetOutline = GetSetting("inset_outline", 1.f) != 0.f;
        config.leftCtrlLooks = GetSetting("look_left_ctrl", 0.f) != 0.f;
        config.hotkeys = HotkeyBindings::Load();
        return config;
    }

    void HeadConfig::Store() const {
        auto& settings = Settings::Get();
        settings.SetNumber("look_sensitivity", std::round(sensitivity));
        settings.SetNumber("look_invert_y", invertY ? 1.f : 0.f);
        settings.SetNumber("move_speed", std::round(moveSpeed));
        settings.SetNumber("inset_outline", insetOutline ? 1.f : 0.f);
        settings.SetNumber("look_left_ctrl", leftCtrlLooks ? 1.f : 0.f);
        hotkeys.Store();
    }

    HeadConfig HeadInput::GetConfig() const {
        HeadConfig config;
        config.sensitivity = m_radiansPerPixel * 1000.f * 180.f / k_pi;
        config.invertY = m_invertY;
        config.moveSpeed = m_metersPerSecond * 1000.f;
        config.insetOutline = m_insetOutline;
        config.leftCtrlLooks = m_leftCtrlLooks;
        config.hotkeys = GetActiveHotkeys();
        return config;
    }

    void HeadInput::SetConfig(const HeadConfig& config) {
        m_radiansPerPixel = std::clamp(config.sensitivity, 1.f, 5000.f) / 1000.f * k_pi / 180.f;
        m_invertY = config.invertY;
        m_metersPerSecond = std::clamp(config.moveSpeed, 1.f, 20000.f) / 1000.f;
        m_insetOutline = config.insetOutline;
        m_leftCtrlLooks = config.leftCtrlLooks;
        SetActiveHotkeys(config.hotkeys);
        g_lookButtonRawFlags = GetLookButtonRawFlags(config.hotkeys.lookButton);
    }

    void HeadInput::Recentre() {
        std::unique_lock lock(m_poseMutex);
        RecentreLocked();
    }

    HeadInput::~HeadInput() {
        Stop();
    }

    void HeadInput::Start() {
        if (IsRunning()) {
            return;
        }

        SetConfig(HeadConfig::Load());

        LARGE_INTEGER frequency{}, now{};
        QueryPerformanceFrequency(&frequency);
        QueryPerformanceCounter(&now);
        {
            std::unique_lock lock(m_poseMutex);
            m_qpcFrequency = (double)frequency.QuadPart;
            m_lastIntegration = now.QuadPart;
            RecentreLocked();
            for (auto& source : m_moveKeyDown) {
                for (auto& down : source) {
                    down = false;
                }
            }
        }
        m_lookByButton = m_lookByKey = m_lookByLeftCtrl = m_looking = m_restoreCursorPending = false;
        m_lookButtonHeld = -1;
        m_lookingPublic = false;
        for (auto& owner : m_keyOwner) {
            owner = k_ownerNone;
        }
        m_keyCapture = KeyCapture::Idle;
        for (auto& swallowed : m_buttonDownSwallowed) {
            swallowed = false;
        }

        HeadInput* expected = nullptr;
        if (!s_instance.compare_exchange_strong(expected, this)) {
            ErrorLog("Head input is already running for another session\n");
            return;
        }

        g_filterRawMouse = false;
        g_filterRawMouseUntil = 0;
        utils::DetourDllAttach("user32.dll", "GetRawInputData", hooked_GetRawInputData, original_GetRawInputData);
        utils::DetourDllAttach("user32.dll", "GetRawInputBuffer", hooked_GetRawInputBuffer, original_GetRawInputBuffer);

        m_threadId = 0;
        m_thread = std::thread([this] { ThreadMain(); });

        Log("Head input: %.3f deg/px%s, %.2f m/s%s\n",
            m_radiansPerPixel.load() * 180.f / k_pi,
            m_invertY ? ", inverted" : "",
            m_metersPerSecond.load(),
            m_leftCtrlLooks ? ", Left Ctrl looks too while the app has the focus" : "");
        Log("Hotkeys: %s\n", DescribeActiveHotkeys().c_str());
    }

    void HeadInput::Stop() {
        if (!IsRunning()) {
            return;
        }

        // The thread publishes its ID once its message queue exists.
        while (!m_threadId) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        PostThreadMessage(m_threadId, WM_QUIT, 0, 0);
        m_thread.join();
        m_thread = {};

        utils::DetourDllDetach("user32.dll", "GetRawInputBuffer", hooked_GetRawInputBuffer, original_GetRawInputBuffer);
        utils::DetourDllDetach("user32.dll", "GetRawInputData", hooked_GetRawInputData, original_GetRawInputData);
        g_filterRawMouse = false;

        s_instance = nullptr;
    }

    ovrPosef HeadInput::GetPose() {
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);

        std::unique_lock lock(m_poseMutex);
        IntegrateMovementLocked(now.QuadPart);

        // Yaw around +Y, then pitch around the yawed +X.
        const float cy = std::cos(m_yaw / 2), sy = std::sin(m_yaw / 2);
        const float cp = std::cos(m_pitch / 2), sp = std::sin(m_pitch / 2);

        ovrPosef pose{};
        pose.Orientation.x = cy * sp;
        pose.Orientation.y = sy * cp;
        pose.Orientation.z = -sy * sp;
        pose.Orientation.w = cy * cp;
        pose.Position.x = m_position.x;
        pose.Position.y = m_position.y;
        pose.Position.z = m_position.z;
        return pose;
    }

    void HeadInput::ThreadMain() {
        SetThreadDescription(GetCurrentThread(), L"PhantomHMD Head Input");
        UiMode::MarkOwnThread();

        // Make sure the thread has a message queue before anyone can post WM_QUIT to it.
        MSG msg;
        PeekMessage(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
        m_threadId = GetCurrentThreadId();

        HMODULE module = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&HeadInput::KeyboardProc),
                           &module);

        HHOOK keyboardHook = SetWindowsHookExW(WH_KEYBOARD_LL, &HeadInput::KeyboardProc, module, 0);
        if (!keyboardHook) {
            ErrorLog("Head input: failed to install the keyboard hook: %u\n", GetLastError());
        }
        HHOOK mouseHook = SetWindowsHookExW(WH_MOUSE_LL, &HeadInput::MouseProc, module, 0);
        if (!mouseHook) {
            ErrorLog("Head input: failed to install the mouse hook: %u\n", GetLastError());
        }

        // Low-level hooks are called through this thread's message loop.
        while (GetMessage(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
        }

        m_lookByButton = m_lookByKey = m_lookByLeftCtrl = false;
        SetLooking(false);

        if (mouseHook) {
            UnhookWindowsHookEx(mouseHook);
        }
        if (keyboardHook) {
            UnhookWindowsHookEx(keyboardHook);
        }
    }

    LRESULT CALLBACK HeadInput::KeyboardProc(int code, WPARAM wParam, LPARAM lParam) {
        HeadInput* const self = s_instance.load();
        if (code == HC_ACTION && self && self->OnKeyboard(wParam, *reinterpret_cast<KBDLLHOOKSTRUCT*>(lParam))) {
            return 1;
        }
        return CallNextHookEx(nullptr, code, wParam, lParam);
    }

    LRESULT CALLBACK HeadInput::MouseProc(int code, WPARAM wParam, LPARAM lParam) {
        HeadInput* const self = s_instance.load();
        if (code == HC_ACTION && self && self->OnMouse(wParam, *reinterpret_cast<MSLLHOOKSTRUCT*>(lParam))) {
            return 1;
        }
        return CallNextHookEx(nullptr, code, wParam, lParam);
    }

    bool HeadInput::IsAppForeground() {
        const HWND foreground = GetForegroundWindow();
        if (!foreground) {
            return false;
        }
        DWORD processId = 0;
        GetWindowThreadProcessId(foreground, &processId);
        return processId == GetCurrentProcessId() || foreground == GetConsoleWindow();
    }

    // Returns true to swallow the key.
    bool HeadInput::OnKeyboard(WPARAM message, const KBDLLHOOKSTRUCT& event) {
        const bool down = !(event.flags & LLKHF_UP);

        // AltGr sends a fake Left Ctrl (scan code 0x21D) before Right Alt; leave it alone.
        if (event.scanCode & 0x200) {
            return false;
        }
        uint32_t key = event.scanCode & 0xFF;
        if (!key) {
            // Injected keys can come without a scan code.
            const UINT scan = MapVirtualKeyW(event.vkCode, MAPVK_VK_TO_VSC_EX);
            key = (scan & 0xFF) | ((scan >> 8) == 0xE0 ? k_keyExtended : 0);
        } else if (event.flags & LLKHF_EXTENDED) {
            key |= k_keyExtended;
        }
        // Some keyboards report Right Shift as extended.
        if (event.vkCode == VK_RSHIFT) {
            key = 0x36;
        }
        if (!(key & 0xFF) || key >= k_keyCodeCount) {
            return false;
        }

        uint8_t& owner = m_keyOwner[key];
        if (!down) {
            const uint8_t previous = owner;
            owner = k_ownerNone;
            if (previous >= k_ownerAction) {
                OnHotkey(previous - k_ownerAction, false);
            }
            return previous >= k_ownerCapture;
        }
        if (owner != k_ownerNone) {
            // Auto-repeat goes to whoever got the press.
            return owner != k_ownerGame;
        }

        // A new press. The key capture for rebinding takes it first.
        if (m_keyCapture == KeyCapture::Waiting) {
            m_capturedKey = key == k_keyEscape ? 0 : key;
            m_keyCapture = key == k_keyEscape ? KeyCapture::Cancelled : KeyCapture::Captured;
            owner = k_ownerCapture;
            return true;
        }

        uint32_t action = k_hotkeyCount + 1;
        if (key == GetActiveKey(Hotkey::Look)) {
            action = (uint32_t)Hotkey::Look;
        } else if (key == k_keyLeftCtrl && m_leftCtrlLooks && IsAppForeground()) {
            // Left Ctrl looks only while the app (or its console) has the focus, so Ctrl shortcuts keep working in
            // other windows.
            action = k_leftCtrlLook;
        } else {
            // The any-time keys, then (only while looking) the others.
            const uint32_t last = m_looking ? k_hotkeyCount : k_firstWhileLooking;
            for (uint32_t i = 1; i < last; i++) {
                if (key == GetActiveKey((Hotkey)i)) {
                    action = i;
                    break;
                }
            }
        }
        if (action > k_hotkeyCount) {
            owner = k_ownerGame;
            return false;
        }
        owner = (uint8_t)(k_ownerAction + action);
        OnHotkey(action, true);
        return true;
    }

    void HeadInput::OnHotkey(uint32_t action, bool down) {
        if (action == k_leftCtrlLook) {
            m_lookByLeftCtrl = down;
            SetLooking(m_lookByButton || m_lookByKey || m_lookByLeftCtrl);
            return;
        }
        const Hotkey hotkey = (Hotkey)action;
        if (hotkey == Hotkey::Look) {
            m_lookByKey = down;
            SetLooking(m_lookByButton || m_lookByKey || m_lookByLeftCtrl);
            return;
        }

        // Movement: held.
        int moveSource = -1;
        int moveKey = 0;
        if (hotkey >= Hotkey::ForwardAlways && hotkey <= Hotkey::DownAlways) {
            moveSource = 0;
            moveKey = (int)(action - (uint32_t)Hotkey::ForwardAlways);
        } else if (hotkey >= Hotkey::Forward && hotkey <= Hotkey::Down) {
            moveSource = 1;
            moveKey = (int)(action - (uint32_t)Hotkey::Forward);
        }
        if (moveSource >= 0) {
            LARGE_INTEGER now{};
            QueryPerformanceCounter(&now);
            std::unique_lock lock(m_poseMutex);
            IntegrateMovementLocked(now.QuadPart);
            m_moveKeyDown[moveSource][moveKey] = down;
            return;
        }

        // Commands: on the press.
        if (!down) {
            return;
        }
        switch (hotkey) {
        case Hotkey::RecentreAlways:
        case Hotkey::Recentre: {
            std::unique_lock lock(m_poseMutex);
            RecentreLocked();
            break;
        }
        case Hotkey::Outline:
            m_insetOutline = !m_insetOutline.load();
            break;
        case Hotkey::Panel:
            if (m_panelToggleHandler) {
                m_panelToggleHandler();
            }
            break;
        case Hotkey::Capture:
        case Hotkey::PerfHud:
            if (m_toolCommandHandler) {
                m_toolCommandHandler(hotkey == Hotkey::Capture ? ToolCommand::Capture : ToolCommand::TogglePerfHud);
            }
            break;
        case Hotkey::UiMode:
            UiMode::Get().Toggle();
            break;
        case Hotkey::ViewerLayout:
            ViewerView::Get().CycleLayout();
            break;
        case Hotkey::ZoomIn:
            ViewerView::Get().ZoomBy(1.f);
            break;
        case Hotkey::ZoomOut:
            ViewerView::Get().ZoomBy(-1.f);
            break;
        case Hotkey::ZoomReset:
            ViewerView::Get().ResetZoom();
            break;
        case Hotkey::InsetView:
        case Hotkey::Magnifier:
        case Hotkey::Reticle:
            if (m_inspectionCommandHandler) {
                static constexpr InspectionCommand commands[] = {InspectionCommand::CycleInsetView,
                                                                 InspectionCommand::CycleMagnifier,
                                                                 InspectionCommand::ToggleReticle};
                m_inspectionCommandHandler(commands[action - (uint32_t)Hotkey::InsetView]);
            }
            break;
        default:
            if (hotkey >= Hotkey::GazeSource && hotkey <= Hotkey::GazeRestart && m_gazeCommandHandler) {
                static constexpr GazeCommand commands[] = {GazeCommand::CycleSource,
                                                           GazeCommand::ToggleLoss,
                                                           GazeCommand::ToggleHold,
                                                           GazeCommand::CycleLatency,
                                                           GazeCommand::CycleNoise,
                                                           GazeCommand::ToggleDropouts,
                                                           GazeCommand::Restart};
                static_assert(std::size(commands) == (uint32_t)Hotkey::GazeRestart + 1 - (uint32_t)Hotkey::GazeSource);
                m_gazeCommandHandler(commands[action - (uint32_t)Hotkey::GazeSource]);
            }
            break;
        }
    }

    // Returns true to swallow the event.
    bool HeadInput::OnMouse(WPARAM message, const MSLLHOOKSTRUCT& event) {
        int button = -1;
        bool down = false;
        switch (message) {
        case WM_LBUTTONDOWN:
            down = true;
            [[fallthrough]];
        case WM_LBUTTONUP:
            button = 0;
            break;
        case WM_RBUTTONDOWN:
            down = true;
            [[fallthrough]];
        case WM_RBUTTONUP:
            button = 1;
            break;
        case WM_MBUTTONDOWN:
            down = true;
            [[fallthrough]];
        case WM_MBUTTONUP:
            button = 2;
            break;
        case WM_XBUTTONDOWN:
            down = true;
            [[fallthrough]];
        case WM_XBUTTONUP:
            button = HIWORD(event.mouseData) == XBUTTON1 ? 3 : 4;
            break;
        }

        // The look button never reaches the game. Its release goes with its press, even if the button was changed
        // meanwhile.
        if (button >= 0 && (down ? button == GetLookButtonIndex(GetActiveLookButton()) && m_lookButtonHeld < 0
                                 : button == m_lookButtonHeld)) {
            m_lookByButton = down;
            m_lookButtonHeld = down ? button : -1;
            SetLooking(m_lookByButton || m_lookByKey || m_lookByLeftCtrl);
            return true;
        }

        // UI mode: over the viewer, the mouse goes to the game's UI (a release always follows its press there).
        if (UiMode::Get().OnMouse(message, event, m_looking)) {
            return true;
        }

        if (message == WM_MOUSEMOVE) {
            if (!m_looking) {
                return false;
            }

            // The event is swallowed, so the cursor stays at the anchor and each event's position is relative to it.
            const LONG dx = event.pt.x - m_anchor.x;
            const LONG dy = event.pt.y - m_anchor.y;
            if (dx || dy) {
                std::unique_lock lock(m_poseMutex);
                m_yaw -= dx * m_radiansPerPixel;
                m_yaw = std::remainder(m_yaw, 2 * k_pi);
                m_pitch += (m_invertY ? dy : -dy) * m_radiansPerPixel;
                m_pitch = std::clamp(m_pitch, -k_pitchLimit, k_pitchLimit);
            }
            return true;
        }

        if (message == WM_MOUSEWHEEL || message == WM_MOUSEHWHEEL) {
            // The wheel while looking zooms the viewer, a step per notch.
            if (m_looking && message == WM_MOUSEWHEEL) {
                ViewerView::Get().ZoomBy((float)GET_WHEEL_DELTA_WPARAM(event.mouseData) / WHEEL_DELTA);
            }
            return m_looking;
        }

        if (button >= 0) {
            // Pair up "down" and "up": an "up" goes wherever its "down" went, so the game never sees a lone one.
            if (down) {
                m_buttonDownSwallowed[button] = m_looking;
                return m_looking;
            }
            const bool swallow = m_buttonDownSwallowed[button];
            m_buttonDownSwallowed[button] = false;
            return swallow;
        }

        return false;
    }

    void HeadInput::SetLooking(bool looking) {
        if (looking == m_looking) {
            return;
        }
        m_looking = looking;
        m_lookingPublic = looking;

        if (!looking) {
            LARGE_INTEGER now{};
            QueryPerformanceCounter(&now);
            g_filterRawMouseUntil = now.QuadPart + (LONGLONG)(m_qpcFrequency * 0.05);
        }
        g_filterRawMouse = looking;

        // The hooks report cursor positions in per-monitor-aware (physical) coordinates; the cursor calls below must
        // use the same. Setting this once at thread start is not enough: hook callbacks run in the process's default
        // DPI context (unaware for most games).
        const DPI_AWARENESS_CONTEXT previousDpiContext =
            SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        auto restoreDpiContext = MakeScopeGuard([&] {
            if (previousDpiContext) {
                SetThreadDpiAwarenessContext(previousDpiContext);
            }
        });

        if (looking) {
            UiMode::Get().OnLookStarted();
            GetCursorPos(&m_anchor);

            MONITORINFO info{sizeof(info)};
            if (GetMonitorInfo(MonitorFromPoint(m_anchor, MONITOR_DEFAULTTONEAREST), &info)) {
                const RECT& r = info.rcMonitor;
                if (m_anchor.x < r.left + k_edgeMargin || m_anchor.x >= r.right - k_edgeMargin ||
                    m_anchor.y < r.top + k_edgeMargin || m_anchor.y >= r.bottom - k_edgeMargin) {
                    m_restoreCursor = m_anchor;
                    m_restoreCursorPending = true;
                    SetCursorPos((r.left + r.right) / 2, (r.top + r.bottom) / 2);
                    // The game may clip the cursor, so read back where it actually landed.
                    GetCursorPos(&m_anchor);
                }
            }
        } else if (m_restoreCursorPending) {
            SetCursorPos(m_restoreCursor.x, m_restoreCursor.y);
            m_restoreCursorPending = false;
        }
    }

    void HeadInput::IntegrateMovementLocked(LONGLONG now) {
        // Cap the step so a stall (breakpoint, loading screen) can't fling the head away.
        const float dt = (float)std::min((now - m_lastIntegration) / m_qpcFrequency, 0.1);
        m_lastIntegration = now;

        const auto held = [&](int key) { return m_moveKeyDown[0][key] || m_moveKeyDown[1][key] ? 1.f : 0.f; };
        const float forward = held(Forward) - held(Backward);
        const float right = held(Right) - held(Left);
        const float up = held(Up) - held(Down);
        if (dt <= 0 || (!forward && !right && !up)) {
            return;
        }

        // Move in the yawed frame (forward stays horizontal when looking up or down). -Z is forward, +X is right.
        const float step = m_metersPerSecond * dt;
        const float s = std::sin(m_yaw), c = std::cos(m_yaw);
        m_position.x += (forward * -s + right * c) * step;
        m_position.y += up * step;
        m_position.z += (forward * -c + right * -s) * step;
    }

    void HeadInput::RecentreLocked() {
        m_yaw = m_pitch = 0;
        m_position = {0, 0, 0};
    }

} // namespace phantomhmd

#endif
