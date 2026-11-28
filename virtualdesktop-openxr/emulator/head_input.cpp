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

        // Scan codes of the numpad keys (without the extended flag; the arrow and navigation keys with the same scan
        // codes have it). They are the same whether Num Lock is on or off.
        constexpr DWORD k_scanNumpad8 = 0x48;
        constexpr DWORD k_scanNumpad2 = 0x50;
        constexpr DWORD k_scanNumpad4 = 0x4B;
        constexpr DWORD k_scanNumpad6 = 0x4D;
        constexpr DWORD k_scanNumpad9 = 0x49;
        constexpr DWORD k_scanNumpad3 = 0x51;
        constexpr DWORD k_scanNumpad5 = 0x4C;

        // Letter keys used while looking (scan codes, so they stay in the same place on non-QWERTY layouts).
        constexpr DWORD k_scanW = 0x11;
        constexpr DWORD k_scanS = 0x1F;
        constexpr DWORD k_scanA = 0x1E;
        constexpr DWORD k_scanD = 0x20;
        constexpr DWORD k_scanE = 0x12;
        constexpr DWORD k_scanQ = 0x10;
        constexpr DWORD k_scanR = 0x13;
        constexpr DWORD k_scanO = 0x18;
        constexpr DWORD k_scanP = 0x19;
        constexpr DWORD k_scanG = 0x22;
        constexpr DWORD k_scanL = 0x26;
        constexpr DWORD k_scanC = 0x2E;
        constexpr DWORD k_scanT = 0x14;
        constexpr DWORD k_scanN = 0x31;
        constexpr DWORD k_scanB = 0x30;
        constexpr DWORD k_scanI = 0x17;
        constexpr DWORD k_scanM = 0x32;
        constexpr DWORD k_scanV = 0x2F;
        constexpr DWORD k_scanX = 0x2D;
        constexpr DWORD k_scanH = 0x23;
        constexpr DWORD k_scanK = 0x25;

        float GetSetting(const char* name, float defaultValue) {
            return Settings::Get().GetNumber(name, defaultValue);
        }

        // Raw Input filtering. The low-level mouse hook keeps mouse messages from the game, but Raw Input (WM_INPUT)
        // is still delivered for events the hook swallows. We are inside the game's process, so we filter what the
        // game reads back through GetRawInputData()/GetRawInputBuffer() instead.
        std::atomic<bool> g_filterRawMouse{false};
        // Keep filtering briefly after looking ends, for events that were queued while looking.
        std::atomic<LONGLONG> g_filterRawMouseUntil{0};

        void FilterRawMouse(RAWINPUT* input) {
            if (input->header.dwType != RIM_TYPEMOUSE) {
                return;
            }
            RAWMOUSE& mouse = input->data.mouse;

            // Mouse Back is the look button and never reaches the game.
            mouse.usButtonFlags &= ~(RI_MOUSE_BUTTON_4_DOWN | RI_MOUSE_BUTTON_4_UP);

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
        return config;
    }

    void HeadConfig::Store() const {
        auto& settings = Settings::Get();
        settings.SetNumber("look_sensitivity", std::round(sensitivity));
        settings.SetNumber("look_invert_y", invertY ? 1.f : 0.f);
        settings.SetNumber("move_speed", std::round(moveSpeed));
        settings.SetNumber("inset_outline", insetOutline ? 1.f : 0.f);
        settings.SetNumber("look_left_ctrl", leftCtrlLooks ? 1.f : 0.f);
    }

    HeadConfig HeadInput::GetConfig() const {
        HeadConfig config;
        config.sensitivity = m_radiansPerPixel * 1000.f * 180.f / k_pi;
        config.invertY = m_invertY;
        config.moveSpeed = m_metersPerSecond * 1000.f;
        config.insetOutline = m_insetOutline;
        config.leftCtrlLooks = m_leftCtrlLooks;
        return config;
    }

    void HeadInput::SetConfig(const HeadConfig& config) {
        m_radiansPerPixel = std::clamp(config.sensitivity, 1.f, 5000.f) / 1000.f * k_pi / 180.f;
        m_invertY = config.invertY;
        m_metersPerSecond = std::clamp(config.moveSpeed, 1.f, 20000.f) / 1000.f;
        m_insetOutline = config.insetOutline;
        m_leftCtrlLooks = config.leftCtrlLooks;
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
        m_lookByButton = m_lookByKey = m_lookByLeftCtrl = m_leftCtrlGames = m_looking = m_restoreCursorPending = false;
        m_lookingPublic = false;
        for (uint32_t i = 0; i < LetterKeyCount; i++) {
            m_letterOurs[i] = m_letterGames[i] = false;
        }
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

        Log("Head input: hold Mouse Back or Right Ctrl%s to look (%.3f deg/px%s), Numpad 8/2/4/6/9/3 to move (%.2f m/s), "
            "Numpad 5 to recentre; while looking also W/S/A/D/E/Q to move, R to recentre, O to toggle the inset "
            "outline, I/M/V for the inspection overlays, X to capture, H for the performance HUD and P to open the "
            "settings panel\n",
            m_leftCtrlLooks ? " (or Left Ctrl while the app has the focus)" : "",
            m_radiansPerPixel.load() * 180.f / k_pi,
            m_invertY ? ", inverted" : "",
            m_metersPerSecond.load());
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

        if (event.vkCode == VK_RCONTROL) {
            m_lookByKey = down;
            SetLooking(m_lookByButton || m_lookByKey || m_lookByLeftCtrl);
            return true;
        }

        // Left Ctrl looks only while the app (or its console) has the focus, so Ctrl shortcuts keep working in other
        // windows. AltGr sends a fake Left Ctrl (scan code 0x21D), which is left alone. Whoever got the press keeps the
        // key until it is released.
        if (event.vkCode == VK_LCONTROL && !(event.scanCode & 0x200)) {
            if (down) {
                if (m_lookByLeftCtrl) {
                    return true;
                }
                if (!m_leftCtrlGames && m_leftCtrlLooks && IsAppForeground()) {
                    m_lookByLeftCtrl = true;
                    SetLooking(true);
                    return true;
                }
                m_leftCtrlGames = true;
                return false;
            }
            if (m_lookByLeftCtrl) {
                m_lookByLeftCtrl = false;
                SetLooking(m_lookByButton || m_lookByKey);
                return true;
            }
            m_leftCtrlGames = false;
            return false;
        }

        if (event.flags & LLKHF_EXTENDED) {
            return false;
        }

        // Letter keys: head movement only while looking.
        int letterKey = -1;
        switch (event.scanCode) {
        case k_scanW:
            letterKey = Forward;
            break;
        case k_scanS:
            letterKey = Backward;
            break;
        case k_scanA:
            letterKey = Left;
            break;
        case k_scanD:
            letterKey = Right;
            break;
        case k_scanE:
            letterKey = Up;
            break;
        case k_scanQ:
            letterKey = Down;
            break;
        case k_scanR:
            letterKey = RecentreKey;
            break;
        case k_scanO:
            letterKey = OutlineKey;
            break;
        case k_scanP:
            letterKey = PanelKey;
            break;
        case k_scanX:
            letterKey = CaptureKey;
            break;
        case k_scanH:
            letterKey = PerfHudKey;
            break;
        case k_scanI:
            letterKey = InsetViewKey;
            break;
        case k_scanM:
            letterKey = MagnifierKey;
            break;
        case k_scanV:
            letterKey = ReticleKey;
            break;
        case k_scanG:
            letterKey = GazeSourceKey;
            break;
        case k_scanL:
            letterKey = GazeLossKey;
            break;
        case k_scanC:
            letterKey = GazeCentreKey;
            break;
        case k_scanT:
            letterKey = GazeLatencyKey;
            break;
        case k_scanN:
            letterKey = GazeNoiseKey;
            break;
        case k_scanB:
            letterKey = GazeDropoutsKey;
            break;
        case k_scanK:
            letterKey = GazeRestartKey;
            break;
        }
        if (letterKey >= 0) {
            // Whoever got the press keeps the key (including auto-repeat) until it is released.
            if (down) {
                if (m_letterGames[letterKey] || (!m_letterOurs[letterKey] && !m_looking)) {
                    m_letterGames[letterKey] = true;
                    return false;
                }
                const bool firstPress = !m_letterOurs[letterKey];
                m_letterOurs[letterKey] = true;
                if (letterKey == RecentreKey) {
                    if (firstPress) {
                        std::unique_lock lock(m_poseMutex);
                        RecentreLocked();
                    }
                    return true;
                }
                if (letterKey == OutlineKey) {
                    if (firstPress) {
                        m_insetOutline = !m_insetOutline.load();
                    }
                    return true;
                }
                if (letterKey == PanelKey) {
                    if (firstPress && m_panelToggleHandler) {
                        m_panelToggleHandler();
                    }
                    return true;
                }
                if (letterKey == CaptureKey || letterKey == PerfHudKey) {
                    if (firstPress && m_toolCommandHandler) {
                        m_toolCommandHandler(letterKey == CaptureKey ? ToolCommand::Capture
                                                                     : ToolCommand::TogglePerfHud);
                    }
                    return true;
                }
                if (letterKey >= InsetViewKey && letterKey <= ReticleKey) {
                    if (firstPress && m_inspectionCommandHandler) {
                        static constexpr InspectionCommand commands[] = {InspectionCommand::CycleInsetView,
                                                                         InspectionCommand::CycleMagnifier,
                                                                         InspectionCommand::ToggleReticle};
                        static_assert(std::size(commands) == GazeSourceKey - InsetViewKey);
                        m_inspectionCommandHandler(commands[letterKey - InsetViewKey]);
                    }
                    return true;
                }
                if (letterKey >= GazeSourceKey) {
                    if (firstPress && m_gazeCommandHandler) {
                        static constexpr GazeCommand commands[] = {GazeCommand::CycleSource,
                                                                   GazeCommand::ToggleLoss,
                                                                   GazeCommand::ToggleHold,
                                                                   GazeCommand::CycleLatency,
                                                                   GazeCommand::CycleNoise,
                                                                   GazeCommand::ToggleDropouts,
                                                                   GazeCommand::Restart};
                        static_assert(std::size(commands) == LetterKeyCount - GazeSourceKey);
                        m_gazeCommandHandler(commands[letterKey - GazeSourceKey]);
                    }
                    return true;
                }
            } else {
                if (m_letterGames[letterKey]) {
                    m_letterGames[letterKey] = false;
                    return false;
                }
                if (!m_letterOurs[letterKey]) {
                    return false;
                }
                m_letterOurs[letterKey] = false;
                if (letterKey >= MoveKeyCount) {
                    return true;
                }
            }

            LARGE_INTEGER now{};
            QueryPerformanceCounter(&now);
            std::unique_lock lock(m_poseMutex);
            IntegrateMovementLocked(now.QuadPart);
            m_moveKeyDown[1][letterKey] = down;
            return true;
        }

        int moveKey = -1;
        switch (event.scanCode) {
        case k_scanNumpad8:
            moveKey = Forward;
            break;
        case k_scanNumpad2:
            moveKey = Backward;
            break;
        case k_scanNumpad4:
            moveKey = Left;
            break;
        case k_scanNumpad6:
            moveKey = Right;
            break;
        case k_scanNumpad9:
            moveKey = Up;
            break;
        case k_scanNumpad3:
            moveKey = Down;
            break;
        case k_scanNumpad5:
            if (down) {
                std::unique_lock lock(m_poseMutex);
                RecentreLocked();
            }
            return true;
        default:
            return false;
        }

        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        std::unique_lock lock(m_poseMutex);
        IntegrateMovementLocked(now.QuadPart);
        m_moveKeyDown[0][moveKey] = down;
        return true;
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

        // Mouse Back is the look button and never reaches the game.
        if (button == 3) {
            m_lookByButton = down;
            SetLooking(m_lookByButton || m_lookByKey || m_lookByLeftCtrl);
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
