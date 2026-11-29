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

#include "ui_mode.h"
#include "viewer_layout.h"
#include "log.h"
#include "runtime.h"
#include "settings.h"
#include "utils.h"

namespace phantomhmd {

    using namespace virtualdesktop_openxr::log;

    namespace {

        thread_local bool t_ownThread = false;

        DEFINE_DETOUR_FUNCTION(BOOL, GetCursorPos, LPPOINT point) {
            if (!t_ownThread && point) {
                HWND window;
                POINT client;
                if (UiMode::Get().GetOverridePoint(window, client) && ClientToScreen(window, &client)) {
                    *point = client;
                    return TRUE;
                }
            }
            return original_GetCursorPos(point);
        }

        DEFINE_DETOUR_FUNCTION(BOOL, GetCursorInfo, PCURSORINFO info) {
            const BOOL result = original_GetCursorInfo(info);
            if (result && !t_ownThread && info) {
                HWND window;
                POINT client;
                if (UiMode::Get().GetOverridePoint(window, client) && ClientToScreen(window, &client)) {
                    info->ptScreenPos = client;
                }
            }
            return result;
        }

        DEFINE_DETOUR_FUNCTION(BOOL, TrackMouseEvent, LPTRACKMOUSEEVENT track) {
            if (!t_ownThread && track && (track->dwFlags & TME_LEAVE) && !(track->dwFlags & TME_CANCEL) &&
                UiMode::Get().IsOverriding()) {
                // The real cursor is over the viewer: leave tracking would end the game's hover at once.
                TRACKMOUSEEVENT copy = *track;
                copy.dwFlags &= ~TME_LEAVE;
                if (!(copy.dwFlags & (TME_HOVER | TME_NONCLIENT | TME_QUERY))) {
                    return TRUE;
                }
                return original_TrackMouseEvent(&copy);
            }
            return original_TrackMouseEvent(track);
        }

        DEFINE_DETOUR_FUNCTION(BOOL, SetCursorPos, int x, int y) {
            if (!t_ownThread && UiMode::Get().IsOverriding()) {
                // The game would move the real cursor off the viewer.
                UiMode::Get().NoteIgnoredSetCursorPos();
                return TRUE;
            }
            return original_SetCursorPos(x, y);
        }

        // The button index (see m_buttonPosted) and whether it is a press, or -1.
        int GetButton(WPARAM message, const MSLLHOOKSTRUCT& event, bool& down) {
            down = false;
            switch (message) {
            case WM_LBUTTONDOWN:
                down = true;
                [[fallthrough]];
            case WM_LBUTTONUP:
                return 0;
            case WM_RBUTTONDOWN:
                down = true;
                [[fallthrough]];
            case WM_RBUTTONUP:
                return 1;
            case WM_MBUTTONDOWN:
                down = true;
                [[fallthrough]];
            case WM_MBUTTONUP:
                return 2;
            case WM_XBUTTONDOWN:
                down = true;
                [[fallthrough]];
            case WM_XBUTTONUP:
                return HIWORD(event.mouseData) == XBUTTON1 ? 3 : 4;
            default:
                return -1;
            }
        }

        // The wParam key state of a client mouse message.
        WORD GetKeyStateFlags(const bool (&buttons)[5]) {
            WORD flags = 0;
            flags |= buttons[0] ? MK_LBUTTON : 0;
            flags |= buttons[1] ? MK_RBUTTON : 0;
            flags |= buttons[2] ? MK_MBUTTON : 0;
            flags |= buttons[3] ? MK_XBUTTON1 : 0;
            flags |= buttons[4] ? MK_XBUTTON2 : 0;
            flags |= (GetAsyncKeyState(VK_SHIFT) & 0x8000) ? MK_SHIFT : 0;
            flags |= (GetAsyncKeyState(VK_CONTROL) & 0x8000) ? MK_CONTROL : 0;
            return flags;
        }

        struct FindWindowState {
            DWORD processId;
            HWND foreground;
            HWND best;
            LONGLONG bestArea;
        };

        BOOL CALLBACK FindGameWindowProc(HWND hwnd, LPARAM param) {
            auto& state = *reinterpret_cast<FindWindowState*>(param);
            DWORD processId = 0;
            GetWindowThreadProcessId(hwnd, &processId);
            if (processId != state.processId || !IsWindowVisible(hwnd) || GetWindow(hwnd, GW_OWNER)) {
                return TRUE;
            }
            // Not ours (the viewer, the settings panel).
            char className[64]{};
            GetClassNameA(hwnd, className, (int)std::size(className));
            if (!_strnicmp(className, "PhantomHMD", 10)) {
                return TRUE;
            }
            RECT client{};
            GetClientRect(hwnd, &client);
            const LONGLONG area = (LONGLONG)client.right * client.bottom;
            if (area <= 0) {
                return TRUE;
            }
            if (hwnd == state.foreground) {
                state.best = hwnd;
                state.bestArea = LLONG_MAX;
            } else if (area > state.bestArea) {
                state.best = hwnd;
                state.bestArea = area;
            }
            return TRUE;
        }

    } // namespace

    UiMode& UiMode::Get() {
        static UiMode instance;
        return instance;
    }

    void UiMode::MarkOwnThread() {
        t_ownThread = true;
    }

    BOOL UiMode::GetRealCursorPos(POINT* point) {
        return original_GetCursorPos ? original_GetCursorPos(point) : ::GetCursorPos(point);
    }

    void UiMode::Start() {
        if (m_started.exchange(true)) {
            return;
        }
        m_enabled = Settings::Get().GetNumber("ui_mode", 1.f) != 0.f;
        Log("UI mode: %s at start (ui_mode)\n", m_enabled ? "on" : "off");
        {
            std::unique_lock lock(m_mutex);
            m_target = {};
            m_overriding = false;
            m_overUi = false;
            m_gameWindow = nullptr;
        }
        for (auto& posted : m_buttonPosted) {
            posted = false;
        }
        m_loggedSetCursorPos = false;
        virtualdesktop_openxr::utils::DetourDllAttach(
            "user32.dll", "GetCursorPos", hooked_GetCursorPos, original_GetCursorPos);
        virtualdesktop_openxr::utils::DetourDllAttach(
            "user32.dll", "GetCursorInfo", hooked_GetCursorInfo, original_GetCursorInfo);
        virtualdesktop_openxr::utils::DetourDllAttach(
            "user32.dll", "TrackMouseEvent", hooked_TrackMouseEvent, original_TrackMouseEvent);
        virtualdesktop_openxr::utils::DetourDllAttach(
            "user32.dll", "SetCursorPos", hooked_SetCursorPos, original_SetCursorPos);
    }

    void UiMode::Stop() {
        if (!m_started.exchange(false)) {
            return;
        }
        // Not saved: the next session starts as this one was left.
        m_enabled = false;
        EndOverride();
        virtualdesktop_openxr::utils::DetourDllDetach(
            "user32.dll", "SetCursorPos", hooked_SetCursorPos, original_SetCursorPos);
        virtualdesktop_openxr::utils::DetourDllDetach(
            "user32.dll", "TrackMouseEvent", hooked_TrackMouseEvent, original_TrackMouseEvent);
        virtualdesktop_openxr::utils::DetourDllDetach(
            "user32.dll", "GetCursorInfo", hooked_GetCursorInfo, original_GetCursorInfo);
        virtualdesktop_openxr::utils::DetourDllDetach(
            "user32.dll", "GetCursorPos", hooked_GetCursorPos, original_GetCursorPos);
        m_viewerWindow = nullptr;
    }

    void UiMode::SetEnabled(bool enabled) {
        if (m_enabled.exchange(enabled) == enabled) {
            return;
        }
        if (!enabled) {
            EndOverride();
        }
        Settings::Get().SetNumber("ui_mode", enabled ? 1.f : 0.f);
        Settings::Get().Save();
        UiTarget target;
        {
            std::unique_lock lock(m_mutex);
            target = m_target;
        }
        if (enabled && target.valid) {
            Log("UI mode on: UI is layer %u (%s, %dx%d)\n",
                target.layerIndex,
                target.cylinder ? "cylinder" : "quad",
                target.imageWidth,
                target.imageHeight);
        } else {
            Log("UI mode %s\n", enabled ? "on (no UI layer yet)" : "off");
        }
    }

    void UiMode::SetTarget(const UiTarget& target) {
        std::unique_lock lock(m_mutex);
        m_target = target;
    }

    bool UiMode::IsOverriding() const {
        std::unique_lock lock(m_mutex);
        return m_overriding && m_gameWindow;
    }

    bool UiMode::GetOverridePoint(HWND& window, POINT& client) const {
        if (!m_enabled) {
            return false;
        }
        float u, v;
        {
            std::unique_lock lock(m_mutex);
            if (!m_overriding || !m_gameWindow) {
                return false;
            }
            window = m_gameWindow;
            u = m_u;
            v = m_v;
        }
        // In the caller's DPI context, so its ScreenToClient() lands on the same point.
        RECT rect{};
        if (!GetClientRect(window, &rect) || rect.right <= 0 || rect.bottom <= 0) {
            return false;
        }
        client.x = std::clamp((LONG)(u * rect.right), 0L, rect.right - 1);
        client.y = std::clamp((LONG)(v * rect.bottom), 0L, rect.bottom - 1);
        return true;
    }

    void UiMode::NoteIgnoredSetCursorPos() {
        if (!m_loggedSetCursorPos.exchange(true)) {
            Log("UI mode: the app called SetCursorPos() while the cursor was on the UI; ignored\n");
        }
    }

    std::string UiMode::GetStatus() const {
        if (!m_enabled) {
            return {};
        }
        std::unique_lock lock(m_mutex);
        if (!m_target.valid) {
            return "UI mode (no UI layer)";
        }
        if (!m_overriding) {
            return "UI mode";
        }
        return m_overUi ? "UI mode: on the UI" : "UI mode: off the UI";
    }

    void UiMode::OnLookStarted() {
        EndOverride();
    }

    void UiMode::EndOverride() {
        std::unique_lock lock(m_mutex);
        m_overriding = false;
        m_overUi = false;
    }

    HWND UiMode::FindAppWindow() {
        FindWindowState state{GetCurrentProcessId(), GetForegroundWindow(), nullptr, 0};
        EnumWindows(FindGameWindowProc, reinterpret_cast<LPARAM>(&state));
        return state.best;
    }

    bool UiMode::AppHasFocus() {
        const HWND foreground = GetForegroundWindow();
        DWORD processId = 0;
        if (!foreground || !GetWindowThreadProcessId(foreground, &processId) || processId != GetCurrentProcessId()) {
            return false;
        }
        char className[64]{};
        GetClassNameA(foreground, className, (int)std::size(className));
        return _strnicmp(className, "PhantomHMD", 10) != 0;
    }

    bool UiMode::FocusApp() {
        if (AppHasFocus()) {
            return true;
        }
        const HWND app = FindAppWindow();
        if (!app || IsIconic(app)) {
            return false;
        }
        if (SetForegroundWindow(app) && GetForegroundWindow() == app) {
            return true;
        }
        // Refused: Windows only lets the process with the latest input take the foreground. An input event of our own
        // (a mouse move by 0, which nothing reacts to) makes it ours.
        INPUT input{};
        input.type = INPUT_MOUSE;
        input.mi.dwFlags = MOUSEEVENTF_MOVE;
        SendInput(1, &input, sizeof(input));
        SetForegroundWindow(app);
        if (GetForegroundWindow() == app) {
            return true;
        }
        // F24, which no keyboard has, as a last resort (some systems ignore the mouse move).
        INPUT keys[2]{};
        keys[0].type = keys[1].type = INPUT_KEYBOARD;
        keys[0].ki.wVk = keys[1].ki.wVk = VK_F24;
        keys[1].ki.dwFlags = KEYEVENTF_KEYUP;
        SendInput(2, keys, sizeof(INPUT));
        SetForegroundWindow(app);
        return GetForegroundWindow() == app;
    }

    bool UiMode::MapToLayer(const UiTarget& target,
                            float clientX,
                            float clientY,
                            float clientWidth,
                            float clientHeight,
                            float& u,
                            float& v) const {
        // The eye pane under the cursor, per the viewer's layout and zoom.
        const ViewerPanes panes = ViewerPanes::Make(clientWidth, clientHeight, target.eyeFov);
        const ViewerPane* pane = panes.At(clientX, clientY);
        if (!pane) {
            return false;
        }
        const uint32_t eye = pane->eye;
        const XrVector2f tangent = pane->ToTangent(clientX, clientY);
        const float tanX = tangent.x;
        const float tanY = tangent.y;

        // The ray through that pixel, from the eye, in the layer's own space.
        const OVR::Posef eyePose(target.eyePose[eye]);
        const OVR::Posef layerPose(target.layerPose);
        const OVR::Posef layerFromWorld = layerPose.Inverted();
        const OVR::Vector3f origin = layerFromWorld.Transform(eyePose.Translation);
        const OVR::Vector3f direction =
            layerFromWorld.Rotate(eyePose.Rotate(OVR::Vector3f(tanX, tanY, -1.f))).Normalized();

        if (!target.cylinder) {
            // The quad is the z = 0 plane, x right, y up, centred on the pose.
            if (std::abs(direction.z) < 1e-6f) {
                return false;
            }
            const float t = -origin.z / direction.z;
            if (t <= 0 || target.quadSize.x <= 0 || target.quadSize.y <= 0) {
                return false;
            }
            const OVR::Vector3f hit = origin + direction * t;
            u = hit.x / target.quadSize.x + 0.5f;
            v = 0.5f - hit.y / target.quadSize.y;
        } else {
            // The inside of a cylinder around the pose's y axis, the arc centred on -z (as OVRNull draws it). The
            // eye is inside, so the hit is the far root.
            const float a = direction.x * direction.x + direction.z * direction.z;
            const float b = 2 * (origin.x * direction.x + origin.z * direction.z);
            const float c = origin.x * origin.x + origin.z * origin.z - target.radius * target.radius;
            const float discriminant = b * b - 4 * a * c;
            if (a < 1e-9f || discriminant < 0 || target.radius <= 0 || target.centralAngle <= 0 ||
                target.aspectRatio <= 0) {
                return false;
            }
            const float t = (-b + std::sqrt(discriminant)) / (2 * a);
            if (t <= 0) {
                return false;
            }
            const OVR::Vector3f hit = origin + direction * t;
            const float angle = std::atan2(hit.x, -hit.z);
            const float height = target.radius * target.centralAngle / target.aspectRatio;
            u = angle / target.centralAngle + 0.5f;
            v = 0.5f - hit.y / height;
        }
        return u >= 0 && u <= 1 && v >= 0 && v <= 1;
    }

    void UiMode::PostToGame(UINT message, WPARAM wParam, float u, float v, bool screenCoordinates) {
        HWND window;
        {
            std::unique_lock lock(m_mutex);
            window = m_gameWindow;
        }
        if (!window) {
            return;
        }
        // In the window's own DPI context, as its messages carry.
        const DPI_AWARENESS_CONTEXT previous =
            SetThreadDpiAwarenessContext(GetWindowDpiAwarenessContext(window));
        RECT rect{};
        if (GetClientRect(window, &rect) && rect.right > 0 && rect.bottom > 0) {
            POINT point{std::clamp((LONG)(u * rect.right), 0L, rect.right - 1),
                        std::clamp((LONG)(v * rect.bottom), 0L, rect.bottom - 1)};
            if (screenCoordinates) {
                ClientToScreen(window, &point);
            }
            PostMessage(window, message, wParam, MAKELPARAM((SHORT)point.x, (SHORT)point.y));
        }
        if (previous) {
            SetThreadDpiAwarenessContext(previous);
        }
    }

    bool UiMode::OnMouse(WPARAM message, const MSLLHOOKSTRUCT& event, bool looking) {
        bool down = false;
        const int button = GetButton(message, event, down);

        // A release goes wherever its press went.
        if (button >= 0 && !down && m_buttonPosted[button]) {
            m_buttonPosted[button] = false;
            float u, v;
            {
                std::unique_lock lock(m_mutex);
                u = m_u;
                v = m_v;
            }
            static constexpr UINT k_up[] = {WM_LBUTTONUP, WM_RBUTTONUP, WM_MBUTTONUP, WM_XBUTTONUP, WM_XBUTTONUP};
            WORD flags = GetKeyStateFlags(m_buttonPosted);
            WPARAM wParam = flags;
            if (button >= 3) {
                wParam = MAKEWPARAM(flags, button == 3 ? XBUTTON1 : XBUTTON2);
            }
            PostToGame(k_up[button], wParam, u, v, false);
            return true;
        }

        if (!m_enabled || looking) {
            return false;
        }

        // Is the cursor over an eye pane of the viewer? The hook's points are physical pixels.
        const HWND viewer = m_viewerWindow;
        if (!viewer || !IsWindowVisible(viewer) || IsIconic(viewer)) {
            EndOverride();
            return false;
        }
        const DPI_AWARENESS_CONTEXT previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        RECT client{};
        POINT point = event.pt;
        const bool overViewer = GetClientRect(viewer, &client) && ScreenToClient(viewer, &point) && point.x >= 0 &&
                                point.y >= 0 && point.x < client.right && point.y < client.bottom &&
                                WindowFromPoint(event.pt) == viewer;
        if (previous) {
            SetThreadDpiAwarenessContext(previous);
        }
        if (!overViewer || client.right < 1) {
            EndOverride();
            return false;
        }

        UiTarget target;
        {
            std::unique_lock lock(m_mutex);
            target = m_target;
        }
        float u = 0, v = 0;
        const bool hit = target.valid && MapToLayer(target,
                                                    point.x + 0.5f,
                                                    point.y + 0.5f,
                                                    (float)client.right,
                                                    (float)client.bottom,
                                                    u,
                                                    v);
        {
            std::unique_lock lock(m_mutex);
            if (!m_overriding || !m_gameWindow || !IsWindow(m_gameWindow)) {
                m_gameWindow = FindAppWindow();
            }
            if (!m_gameWindow) {
                m_overriding = false;
                return false;
            }
            m_overriding = true;
            m_overUi = hit;
            if (hit) {
                m_u = u;
                m_v = v;
            }
            u = m_u;
            v = m_v;
        }

        if (message == WM_MOUSEMOVE) {
            if (hit) {
                PostToGame(WM_MOUSEMOVE, GetKeyStateFlags(m_buttonPosted), u, v, false);
            }
            // The viewer still gets the move (the gaze follows the cursor).
            return false;
        }

        if (!hit) {
            return false;
        }

        if (message == WM_MOUSEWHEEL || message == WM_MOUSEHWHEEL) {
            const WPARAM wParam = MAKEWPARAM(GetKeyStateFlags(m_buttonPosted), HIWORD(event.mouseData));
            PostToGame((UINT)message, wParam, u, v, true);
            return true;
        }

        if (button >= 0 && down) {
            m_buttonPosted[button] = true;
            static constexpr UINT k_down[] = {
                WM_LBUTTONDOWN, WM_RBUTTONDOWN, WM_MBUTTONDOWN, WM_XBUTTONDOWN, WM_XBUTTONDOWN};
            const WORD flags = GetKeyStateFlags(m_buttonPosted);
            WPARAM wParam = flags;
            if (button >= 3) {
                wParam = MAKEWPARAM(flags, button == 3 ? XBUTTON1 : XBUTTON2);
            }
            PostToGame(k_down[button], wParam, u, v, false);
            // The viewer never sees this click: it gives the app the keyboard too (not here: the hook must be quick).
            PostMessage(viewer, k_viewerClickedMessage, 0, 0);
            return true;
        }

        return false;
    }

} // namespace phantomhmd

namespace virtualdesktop_openxr {

    using namespace virtualdesktop_openxr::log;

    // The UI is the largest quad or cylinder layer. The eye poses are the ones OVRNull draws the mirror with: the last
    // projection layer's render poses (or, for a head-locked layer, the eye offsets).
    void OpenXrRuntime::updateUiModeTarget(const std::vector<ovrLayer_Union>& layers) {
        phantomhmd::UiTarget target;
        const ovrLayerEyeFov* projection = nullptr;
        const ovrLayer_Union* ui = nullptr;
        int64_t uiArea = 0;
        uint32_t uiIndex = 0;
        for (uint32_t i = 0; i < layers.size(); i++) {
            const ovrLayer_Union& layer = layers[i];
            if (layer.Header.Type == ovrLayerType_EyeFov || layer.Header.Type == ovrLayerType_EyeFovDepth) {
                projection = &layer.EyeFov;
            } else if (layer.Header.Type == ovrLayerType_Quad || layer.Header.Type == ovrLayerType_Cylinder) {
                const ovrRecti& viewport = layer.Quad.Viewport;
                const int64_t area = (int64_t)viewport.Size.w * viewport.Size.h;
                if (area > uiArea) {
                    ui = &layer;
                    uiArea = area;
                    uiIndex = i;
                }
            }
        }

        if (ui) {
            const bool headLocked = ui->Header.Flags & ovrLayerFlag_HeadLocked;
            for (uint32_t eye = 0; eye < xr::StereoView::Count; eye++) {
                target.eyeFov[eye] = m_cachedEyeFov[eye];
                if (headLocked) {
                    target.eyePose[eye] = m_cachedEyeInfo[eye].HmdToEyePose;
                } else if (projection) {
                    target.eyePose[eye] = projection->RenderPose[eye];
                } else {
                    // No projection layer: no world pose to map from.
                    ui = nullptr;
                    break;
                }
            }
        }
        if (ui) {
            target.valid = true;
            target.layerIndex = uiIndex;
            target.imageWidth = ui->Quad.Viewport.Size.w;
            target.imageHeight = ui->Quad.Viewport.Size.h;
            if (ui->Header.Type == ovrLayerType_Quad) {
                target.layerPose = ui->Quad.QuadPoseCenter;
                target.quadSize = ui->Quad.QuadSize;
            } else {
                target.cylinder = true;
                target.layerPose = ui->Cylinder.CylinderPoseCenter;
                target.radius = ui->Cylinder.CylinderRadius;
                target.centralAngle = ui->Cylinder.CylinderAngle;
                target.aspectRatio = ui->Cylinder.CylinderAspectRatio;
            }
        }
        phantomhmd::UiMode::Get().SetTarget(target);
    }

} // namespace virtualdesktop_openxr

#endif
