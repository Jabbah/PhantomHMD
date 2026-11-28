// MIT License
//
// Copyright(c) 2022-2024 Matthieu Bucchianeri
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

// PhantomHMD viewer window. Replaces the upstream mirror window (mirror_window.cpp) when PHANTOM_HMD is defined.
//
// - Always on top and never activated, so the game keeps keyboard focus even when the viewer is clicked.
// - Shows OVRNull's mirror texture: both eyes side by side.
// - The client area keeps the side-by-side aspect ratio while resizing.
// - First placement is beside the game window. Once the user moves or resizes the viewer, its placement is saved in
//   settings.json and reused.
// - Its window menu (right-click the title bar) opens the settings panel.
// - The window thread is per-monitor DPI aware, so the image is not scaled by DWM on a high-DPI desktop.
// - The window thread only pumps messages. Rendering and Present() happen on the app's frame thread, right after
//   ovr_EndFrame(), using a flip-model swapchain that never blocks the app.
// - The inspection overlays that belong to the viewer (gaze reticle, magnifier; see inspection.h) are drawn over the
//   mirror image there too, so they update with the app's frames. The reticle therefore shows the gaze as it was when
//   the frame was presented, next to the inset that frame used.
// - So is the performance HUD (perf_hud.h), whose bitmap the window thread redraws with the title, 4 times a second.

#include "pch.h"

#ifdef PHANTOM_HMD

#include <dwmapi.h>
#pragma comment(lib, "dwmapi.lib")

#include "log.h"
#include "runtime.h"
#include "utils.h"

namespace virtualdesktop_openxr {

    using namespace virtualdesktop_openxr::log;
    using namespace virtualdesktop_openxr::utils;

    // Named to match the friend declaration in runtime.h (mirror_window.cpp is compiled out under PHANTOM_HMD).
    LRESULT CALLBACK wndProcWrapper(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        return static_cast<OpenXrRuntime*>(GetInstance())->mirrorWindowProc(hwnd, msg, wParam, lParam);
    }

    namespace {

        constexpr wchar_t k_viewerClassName[] = L"PhantomHMDViewerWindow";
        // Window menu item that opens the settings panel (system command IDs must be below 0xF000, low 4 bits clear).
        constexpr UINT k_settingsPanelCommand = 0x0010;
        constexpr UINT k_captureCommand = 0x0020;
        constexpr UINT k_perfHudCommand = 0x0030;
        constexpr UINT k_uiModeCommand = 0x0040;
        // Frames in the HUD's graph.
        constexpr size_t k_hudGraphFrames = 240;
        constexpr DWORD k_viewerStyle = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME;
        constexpr DWORD k_viewerExStyle = WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
        constexpr UINT_PTR k_titleTimerId = 1;
        // Often enough for the gaze status in the title to follow the hotkeys.
        constexpr UINT k_titlePeriodMs = 250;
        constexpr LONG k_minClientHeight = 120;

        // Shared between the window thread (writer) and the frame thread (reader).
        std::atomic<LONG> g_clientWidth{0};
        std::atomic<LONG> g_clientHeight{0};
        // Written by the frame thread, read by the window thread for the title.
        std::atomic<uint32_t> g_fps{0};
        // Width / height of the whole side-by-side image (2 eyes).
        std::atomic<float> g_aspect{2.f};

        // Size of the non-client frame (window size minus client size).
        SIZE getFrameSize(HWND hwnd) {
            RECT window{}, client{};
            GetWindowRect(hwnd, &window);
            GetClientRect(hwnd, &client);
            return {(window.right - window.left) - client.right, (window.bottom - window.top) - client.bottom};
        }

        // Largest window rect inside `area` whose client area has the given aspect ratio, centred in `area`.
        RECT fitInArea(const RECT& area, SIZE frame, float aspect) {
            const LONG availWidth = std::max(1L, (area.right - area.left) - frame.cx);
            const LONG availHeight = std::max(1L, (area.bottom - area.top) - frame.cy);
            LONG clientWidth = availWidth;
            LONG clientHeight = (LONG)(clientWidth / aspect);
            if (clientHeight > availHeight) {
                clientHeight = availHeight;
                clientWidth = (LONG)(clientHeight * aspect);
            }
            const LONG width = clientWidth + frame.cx;
            const LONG height = clientHeight + frame.cy;
            const LONG left = area.left + ((area.right - area.left) - width) / 2;
            const LONG top = area.top + ((area.bottom - area.top) - height) / 2;
            return {left, top, left + width, top + height};
        }

        // Default placement: in the widest free strip beside the game window on its monitor, or the right half of
        // the monitor's work area when the game leaves no usable space.
        RECT getDefaultPlacement(HWND hwnd, float aspect) {
            HWND gameWindow = GetForegroundWindow();
            DWORD gamePid = 0;
            if (gameWindow) {
                GetWindowThreadProcessId(gameWindow, &gamePid);
            }
            if (gamePid != GetCurrentProcessId()) {
                gameWindow = nullptr;
            }

            MONITORINFO monitorInfo{sizeof(monitorInfo)};
            GetMonitorInfo(MonitorFromWindow(gameWindow, MONITOR_DEFAULTTOPRIMARY), &monitorInfo);
            const RECT work = monitorInfo.rcWork;

            RECT area = {work.left + (work.right - work.left) / 2, work.top, work.right, work.bottom};
            if (gameWindow) {
                RECT game{};
                if (DwmGetWindowAttribute(gameWindow, DWMWA_EXTENDED_FRAME_BOUNDS, &game, sizeof(game)) != S_OK) {
                    GetWindowRect(gameWindow, &game);
                }
                const LONG freeLeft = game.left - work.left;
                const LONG freeRight = work.right - game.right;
                constexpr LONG minStrip = 320;
                if (freeRight >= minStrip && freeRight >= freeLeft) {
                    area = {game.right, work.top, work.right, work.bottom};
                } else if (freeLeft >= minStrip) {
                    area = {work.left, work.top, game.left, work.bottom};
                }
            }

            return fitInArea(area, getFrameSize(hwnd), aspect);
        }

        bool loadPlacement(RECT& rect) {
            // settings.json, or the HKCU values older versions saved (as DWORDs, so negative values wrapped).
            const char* names[] = {"viewer_left", "viewer_top", "viewer_right", "viewer_bottom"};
            LONG* values[] = {&rect.left, &rect.top, &rect.right, &rect.bottom};
            for (size_t i = 0; i < std::size(names); i++) {
                const float value = phantomhmd::Settings::Get().GetNumber(names[i], NAN);
                if (std::isnan(value)) {
                    return false;
                }
                *values[i] = value >= 2147483648.f ? (LONG)(int64_t)(value - 4294967296.f) : (LONG)value;
            }

            // Reject placements that are degenerate or no longer on any monitor (eg: a monitor was unplugged).
            return rect.right - rect.left >= 2 * k_minClientHeight && rect.bottom - rect.top >= k_minClientHeight &&
                   MonitorFromRect(&rect, MONITOR_DEFAULTTONULL);
        }

        void savePlacement(HWND hwnd) {
            RECT rect{};
            if (!GetWindowRect(hwnd, &rect)) {
                return;
            }
            const char* names[] = {"viewer_left", "viewer_top", "viewer_right", "viewer_bottom"};
            const LONG values[] = {rect.left, rect.top, rect.right, rect.bottom};
            auto& settings = phantomhmd::Settings::Get();
            for (size_t i = 0; i < std::size(names); i++) {
                settings.SetNumber(names[i], (float)values[i]);
            }
            settings.Save();
            Log("Viewer placement saved: %ld,%ld %ldx%ld\n",
                rect.left,
                rect.top,
                rect.right - rect.left,
                rect.bottom - rect.top);
        }

        // Keep the client area at the side-by-side aspect ratio while the user drags an edge or a corner.
        void constrainSizing(HWND hwnd, WPARAM edge, RECT* rect) {
            const SIZE frame = getFrameSize(hwnd);
            const float aspect = g_aspect;
            LONG clientWidth = (rect->right - rect->left) - frame.cx;
            LONG clientHeight = (rect->bottom - rect->top) - frame.cy;

            if (edge == WMSZ_TOP || edge == WMSZ_BOTTOM) {
                clientHeight = std::max(clientHeight, k_minClientHeight);
                clientWidth = (LONG)(clientHeight * aspect);
                rect->right = rect->left + clientWidth + frame.cx;
            } else {
                clientWidth = std::max(clientWidth, (LONG)(k_minClientHeight * aspect));
                clientHeight = (LONG)(clientWidth / aspect);
                if (edge == WMSZ_LEFT || edge == WMSZ_TOPLEFT) {
                    rect->left = rect->right - (clientWidth + frame.cx);
                } else {
                    rect->right = rect->left + clientWidth + frame.cx;
                }
                if (edge == WMSZ_TOPLEFT || edge == WMSZ_TOPRIGHT) {
                    rect->top = rect->bottom - (clientHeight + frame.cy);
                } else {
                    rect->bottom = rect->top + clientHeight + frame.cy;
                }
            }
        }

        void updateClientSize(HWND hwnd) {
            RECT client{};
            GetClientRect(hwnd, &client);
            g_clientWidth = client.right;
            g_clientHeight = client.bottom;
        }

        struct ViewerOverlayConstants {
            float reticle[2][4];
            float loupe[4];
            float loupeSource[4];
            float loupeMark[4];
            float scale[4];
            float hud[4];
        };

        // Maps between an eye pane of the viewer (client pixels) and tangent space in that eye's FOV, as OVRNull draws
        // the mirror: each eye fills its half of the client area.
        struct PaneMapping {
            float paneWidth;
            float height;
            XrFovf fov[2];

            XrVector2f toClient(uint32_t eye, float tanX, float tanY) const {
                const float left = tan(fov[eye].angleLeft), right = tan(fov[eye].angleRight);
                const float up = tan(fov[eye].angleUp), down = tan(fov[eye].angleDown);
                return {eye * paneWidth + (tanX - left) / (right - left) * paneWidth,
                        (up - tanY) / (up - down) * height};
            }
            XrVector2f toTangent(uint32_t eye, float x, float y) const {
                const float left = tan(fov[eye].angleLeft), right = tan(fov[eye].angleRight);
                const float up = tan(fov[eye].angleUp), down = tan(fov[eye].angleDown);
                return {left + (x - eye * paneWidth) / paneWidth * (right - left), up - y / height * (up - down)};
            }
        };

        // The point on the edge of the rectangle [left, right] x [top, bottom] nearest to p.
        XrVector2f nearestOnEdge(XrVector2f p, float left, float top, float right, float bottom) {
            XrVector2f q{std::clamp(p.x, left, right), std::clamp(p.y, top, bottom)};
            if (q.x == p.x && q.y == p.y) {
                // Inside: move to the nearest side.
                const float distances[] = {p.x - left, right - p.x, p.y - top, bottom - p.y};
                const size_t side = std::min_element(std::begin(distances), std::end(distances)) - std::begin(distances);
                if (side == 0) {
                    q.x = left;
                } else if (side == 1) {
                    q.x = right;
                } else if (side == 2) {
                    q.y = top;
                } else {
                    q.y = bottom;
                }
            }
            return q;
        }

    } // namespace

    void OpenXrRuntime::createMirrorWindow() {
        const auto& eyeSize = m_cachedEyeInfo[xr::StereoView::Left].DistortedViewport.Size;
        g_aspect = eyeSize.h > 0 ? 2.f * eyeSize.w / eyeSize.h : 2.f;
        g_clientWidth = g_clientHeight = 0;
        g_fps = 0;

        m_mirrorWindowReady = false;
        m_mirrorWindowThread = std::thread([&]() {
            // Make this window per-monitor DPI aware regardless of the app's own awareness, so DWM does not scale
            // (and blur) the image. Window coordinates on this thread are physical pixels.
            SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
            phantomhmd::UiMode::MarkOwnThread();

            WNDCLASSEXW wndClassEx = {sizeof(wndClassEx)};
            wndClassEx.lpfnWndProc = wndProcWrapper;
            wndClassEx.style = CS_HREDRAW | CS_VREDRAW;
            wndClassEx.hCursor = LoadCursor(nullptr, IDC_ARROW);
            wndClassEx.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
            wndClassEx.lpszClassName = k_viewerClassName;
            CHECK_MSG(GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                             GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                         (LPCWSTR)&wndProcWrapper,
                                         &wndClassEx.hInstance),
                      "Failed to get DLL handle");
            // We may let this fail if the class was already registered by a previous session.
            RegisterClassExW(&wndClassEx);

            const std::string title = RUNTIME_PRETTY_NAME " - " + m_applicationName;
            // Create hidden first, so the real frame size (which depends on DPI) can be measured before placing it.
            HWND hwnd = CreateWindowExW(k_viewerExStyle,
                                        k_viewerClassName,
                                        xr::utf8_to_wide(title).c_str(),
                                        k_viewerStyle,
                                        CW_USEDEFAULT,
                                        CW_USEDEFAULT,
                                        640,
                                        360,
                                        nullptr,
                                        nullptr,
                                        wndClassEx.hInstance,
                                        nullptr);
            CHECK_MSG(hwnd, "Failed to CreateWindowExW()");

            RECT placement{};
            const bool restored = loadPlacement(placement);
            if (!restored) {
                placement = getDefaultPlacement(hwnd, g_aspect);
            } else {
                // Keep the saved width; fix the height if the eye aspect ratio changed since it was saved.
                constrainSizing(hwnd, WMSZ_RIGHT, &placement);
            }
            SetWindowPos(hwnd,
                         HWND_TOPMOST,
                         placement.left,
                         placement.top,
                         placement.right - placement.left,
                         placement.bottom - placement.top,
                         SWP_NOACTIVATE);
            updateClientSize(hwnd);
            Log("Viewer window %s at %ld,%ld %ldx%ld (client %ldx%ld)\n",
                restored ? "restored" : "placed",
                placement.left,
                placement.top,
                placement.right - placement.left,
                placement.bottom - placement.top,
                g_clientWidth.load(),
                g_clientHeight.load());

            {
                std::unique_lock lock(m_mirrorWindowMutex);
                m_mirrorWindowHwnd = hwnd;
            }
            m_mirrorWindowReady = true;
            // The cursor over the eye panes is the emulated gaze.
            m_emulatedGaze.SetViewerWindow(hwnd);
            phantomhmd::UiMode::Get().SetViewerWindow(hwnd);

            // The window menu opens the settings panel.
            if (HMENU menu = GetSystemMenu(hwnd, FALSE)) {
                AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                // The key names are filled in when the menu opens (WM_INITMENU), as the hotkeys can change.
                AppendMenuW(menu, MF_STRING, k_settingsPanelCommand, L"Settings panel");
                AppendMenuW(menu, MF_STRING, k_captureCommand, L"Capture");
                AppendMenuW(menu, MF_STRING, k_perfHudCommand, L"Performance HUD");
                AppendMenuW(menu, MF_STRING, k_uiModeCommand, L"UI mode");
            }

            // Show without taking focus from the app.
            ShowWindow(hwnd, SW_SHOWNOACTIVATE);
            SetTimer(hwnd, k_titleTimerId, k_titlePeriodMs, nullptr);

            MSG msg;
            while (GetMessage(&msg, nullptr, 0, 0) > 0) {
                TranslateMessage(&msg);
                DispatchMessage(&msg);
            }

            m_emulatedGaze.SetViewerWindow(nullptr);
            phantomhmd::UiMode::Get().SetViewerWindow(nullptr);

            // Free resources ASAP.
            {
                std::unique_lock lock(m_mirrorWindowMutex);
                m_mirrorWindowSwapchain.Reset();
                m_mirrorSRV.Reset();
                m_mirrorCopy.Reset();
                m_mirrorTexture.Reset();
                ovr_DestroyMirrorTexture(m_ovrSession, m_ovrMirrorSwapChain);
                m_ovrMirrorSwapChain = nullptr;
                m_mirrorWindowHwnd = nullptr;
            }
        });
    }

    // Called on the app's frame thread after ovr_EndFrame(), which has just drawn both eyes into the mirror texture.
    void OpenXrRuntime::updateMirrorWindow(bool preferSRGB) {
        std::unique_lock lock(m_mirrorWindowMutex);

        g_fps = (uint32_t)m_frameTimes.size();

        if (!m_mirrorWindowReady || !m_mirrorWindowHwnd || !IsWindowVisible(m_mirrorWindowHwnd)) {
            return;
        }

        const UINT width = (UINT)g_clientWidth.load();
        const UINT height = (UINT)g_clientHeight.load();
        if (!width || !height) {
            return;
        }

        // Flip-model swapchain. Its buffers are always UNORM (flip model has no sRGB swapchain formats); the sRGB
        // mirror texture is copied into it as-is, which keeps the sRGB-encoded bytes the display expects.
        if (!m_mirrorWindowSwapchain) {
            ComPtr<IDXGIDevice1> dxgiDevice;
            CHECK_HRCMD(m_ovrSubmissionDevice->QueryInterface(IID_PPV_ARGS(dxgiDevice.ReleaseAndGetAddressOf())));
            ComPtr<IDXGIAdapter> dxgiAdapter;
            CHECK_HRCMD(dxgiDevice->GetAdapter(&dxgiAdapter));
            ComPtr<IDXGIFactory2> dxgiFactory;
            CHECK_HRCMD(dxgiAdapter->GetParent(IID_PPV_ARGS(dxgiFactory.ReleaseAndGetAddressOf())));

            DXGI_SWAP_CHAIN_DESC1 swapchainDesc{};
            swapchainDesc.Width = width;
            swapchainDesc.Height = height;
            swapchainDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            swapchainDesc.SampleDesc.Count = 1;
            swapchainDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            swapchainDesc.BufferCount = 2;
            swapchainDesc.Scaling = DXGI_SCALING_STRETCH;
            swapchainDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            swapchainDesc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
            CHECK_HRCMD(dxgiFactory->CreateSwapChainForHwnd(m_ovrSubmissionDevice.Get(),
                                                            m_mirrorWindowHwnd,
                                                            &swapchainDesc,
                                                            nullptr,
                                                            nullptr,
                                                            m_mirrorWindowSwapchain.ReleaseAndGetAddressOf()));
            // We own the window; do not let DXGI react to Alt+Enter on it.
            dxgiFactory->MakeWindowAssociation(m_mirrorWindowHwnd, DXGI_MWA_NO_WINDOW_CHANGES);
        }

        // (Re)create the mirror texture on first use, resize, or when the sRGB-ness of the app's layer changes.
        bool needNewMirror = !m_mirrorTexture;
        if (m_mirrorTexture) {
            D3D11_TEXTURE2D_DESC mirrorDesc;
            m_mirrorTexture->GetDesc(&mirrorDesc);
            needNewMirror = mirrorDesc.Width != width || mirrorDesc.Height != height ||
                            isSRGBFormat(mirrorDesc.Format) != preferSRGB;
        }
        if (needNewMirror) {
            TraceLoggingWrite(g_traceProvider, "MirrorWindow", TLArg(width, "Width"), TLArg(height, "Height"));

            m_mirrorSRV.Reset();
            m_mirrorCopy.Reset();
            m_mirrorTexture.Reset();
            if (m_ovrMirrorSwapChain) {
                ovr_DestroyMirrorTexture(m_ovrSession, m_ovrMirrorSwapChain);
                m_ovrMirrorSwapChain = nullptr;
            }

            CHECK_HRCMD(m_mirrorWindowSwapchain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0));

            ovrMirrorTextureDesc mirrorDesc{};
            mirrorDesc.Format = preferSRGB ? OVR_FORMAT_R8G8B8A8_UNORM_SRGB : OVR_FORMAT_R8G8B8A8_UNORM;
            mirrorDesc.Width = width;
            mirrorDesc.Height = height;
            mirrorDesc.MirrorOptions = ovrMirrorOption_Default;
            CHECK_OVRCMD(ovr_CreateMirrorTextureWithOptionsDX(
                m_ovrSession, m_ovrSubmissionDevice.Get(), &mirrorDesc, &m_ovrMirrorSwapChain));
            CHECK_OVRCMD(ovr_GetMirrorTextureBufferDX(
                m_ovrSession, m_ovrMirrorSwapChain, IID_PPV_ARGS(m_mirrorTexture.ReleaseAndGetAddressOf())));

            // The new mirror texture is only drawn into from the next ovr_EndFrame().
            return;
        }

        TraceLocalActivity(presentMirrorWindow);
        TraceLoggingWriteStart(presentMirrorWindow, "PresentMirrorWindow");

        // Let those fail silently so we never crash or stall the application.
        ComPtr<ID3D11Texture2D> backBuffer;
        if (SUCCEEDED(m_mirrorWindowSwapchain->GetBuffer(0, IID_PPV_ARGS(backBuffer.ReleaseAndGetAddressOf())))) {
            m_ovrSubmissionContext->CopyResource(backBuffer.Get(), m_mirrorTexture.Get());
            drawViewerOverlays(backBuffer.Get(), width, height);
            if (m_captureThisFrame) {
                captureViewerImage(backBuffer.Get(), width, height);
            }
            // DO_NOT_WAIT: if the desktop compositor is behind (eg: 60 Hz desktop, 90 Hz app), drop this frame rather
            // than blocking the app's frame loop.
            m_mirrorWindowSwapchain->Present(0, DXGI_PRESENT_DO_NOT_WAIT);
        }

        TraceLoggingWriteStop(presentMirrorWindow, "PresentMirrorWindow");
    }

    // Called from updateMirrorWindow() (frame thread, mirror mutex held), after the mirror image was copied to the back
    // buffer: draws the gaze reticle and the magnifier over it.
    void OpenXrRuntime::drawViewerOverlays(ID3D11Texture2D* backBuffer, UINT width, UINT height) {
        if (!m_viewerOverlayPS) {
            return;
        }
        const phantomhmd::InspectionConfig config = m_inspection.GetConfig();

        // Window coordinates as the viewer's (per-monitor DPI aware) thread sees them.
        const DPI_AWARENESS_CONTEXT previousDpiContext =
            SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        auto restoreDpiContext = MakeScopeGuard([&] { SetThreadDpiAwarenessContext(previousDpiContext); });
        const float dpiScale = std::max(1.f, GetDpiForWindow(m_mirrorWindowHwnd) / 96.f);

        PaneMapping pane;
        pane.paneWidth = width / 2.f;
        pane.height = (float)height;
        pane.fov[0] = m_cachedEyeFov[xr::StereoView::Left];
        pane.fov[1] = m_cachedEyeFov[xr::StereoView::Right];

        ViewerOverlayConstants constants{};
        constants.scale[0] = dpiScale;
        bool anything = false;

        // Gaze reticle, on each eye pane (the gaze is one direction in view space; a canted eye's pane is turned).
        XrVector2f gaze{};
        if (config.reticle && m_emulatedGaze.IsRunning() && m_emulatedGaze.GetGaze(gaze)) {
            for (uint32_t eye = 0; eye < xr::StereoView::Count; eye++) {
                const float yaw = getEyeYawAngle(eye);
                if (std::abs(gaze.x - yaw) >= (float)M_PI_2 || std::abs(gaze.y) >= (float)M_PI_2) {
                    continue;
                }
                const XrVector2f centre = pane.toClient(eye, tan(gaze.x - yaw), tan(gaze.y));
                constants.reticle[eye][0] = centre.x;
                constants.reticle[eye][1] = centre.y;
                constants.reticle[eye][2] = 10.f * dpiScale;
                constants.reticle[eye][3] = 1.f;
                anything = true;
            }
        }

        // Magnifier, at the cursor when it is over the viewer.
        ID3D11ShaderResourceView* loupeSource = nullptr;
        POINT cursor{};
        // The frame thread is the app's: UI mode would report the game's cursor to it.
        if (config.magnifier && phantomhmd::UiMode::GetRealCursorPos(&cursor) && ScreenToClient(m_mirrorWindowHwnd, &cursor) &&
            cursor.x >= 0 && cursor.y >= 0 && cursor.x < (LONG)width && cursor.y < (LONG)height) {
            const uint32_t eye = cursor.x < pane.paneWidth ? 0 : 1;
            const XrVector2f cursorPoint{cursor.x + 0.5f, cursor.y + 0.5f};
            XrVector2f focus = cursorPoint;
            const QuadInspectInfo& info = m_quadInspectInfo[eye];
            const bool quad = m_isQuadSession && info.valid && info.srv;

            if (config.magnifierAtEdge && quad) {
                // The inset's rectangle in the pane (the inner and outer views of an eye share its orientation).
                const XrVector2f topLeft = pane.toClient(eye, tan(info.innerFov.angleLeft), tan(info.innerFov.angleUp));
                const XrVector2f bottomRight =
                    pane.toClient(eye, tan(info.innerFov.angleRight), tan(info.innerFov.angleDown));
                focus = nearestOnEdge(cursorPoint, topLeft.x, topLeft.y, bottomRight.x, bottomRight.y);
                constants.loupeMark[0] = focus.x;
                constants.loupeMark[1] = focus.y;
                constants.loupeMark[2] = 1.f;
            }

            if (quad) {
                // The composited image, which covers the outer view's FOV at the inner views' pixel density.
                const XrVector2f tangent = pane.toTangent(eye, focus.x, focus.y);
                const float left = tan(info.outerFov.angleLeft), right = tan(info.outerFov.angleRight);
                const float up = tan(info.outerFov.angleUp), down = tan(info.outerFov.angleDown);
                constants.loupeSource[0] = (tangent.x - left) / (right - left) * info.size.w;
                constants.loupeSource[1] = (up - tangent.y) / (up - down) * info.size.h;
                constants.loupeSource[2] = (float)info.size.w;
                constants.loupeSource[3] = (float)info.size.h;
                loupeSource = info.srv.Get();
            } else {
                // Stereo: the viewer image itself, from a typeless copy of the mirror texture, so it can be read
                // as raw (sRGB-encoded) values like the back buffer takes them.
                if (!m_mirrorSRV) {
                    D3D11_TEXTURE2D_DESC copyDesc;
                    m_mirrorTexture->GetDesc(&copyDesc);
                    copyDesc.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS;
                    copyDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                    copyDesc.MiscFlags = 0;
                    copyDesc.CPUAccessFlags = 0;
                    copyDesc.Usage = D3D11_USAGE_DEFAULT;
                    CHECK_HRCMD(m_ovrSubmissionDevice->CreateTexture2D(
                        &copyDesc, nullptr, m_mirrorCopy.ReleaseAndGetAddressOf()));
                    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
                    srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
                    srvDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
                    srvDesc.Texture2D.MipLevels = 1;
                    CHECK_HRCMD(m_ovrSubmissionDevice->CreateShaderResourceView(
                        m_mirrorCopy.Get(), &srvDesc, m_mirrorSRV.ReleaseAndGetAddressOf()));
                }
                m_ovrSubmissionContext->CopyResource(m_mirrorCopy.Get(), m_mirrorTexture.Get());
                constants.loupeSource[0] = focus.x;
                constants.loupeSource[1] = focus.y;
                constants.loupeSource[2] = (float)width;
                constants.loupeSource[3] = (float)height;
                loupeSource = m_mirrorSRV.Get();
            }

            if (loupeSource) {
                constants.loupe[0] = cursorPoint.x;
                constants.loupe[1] = cursorPoint.y;
                constants.loupe[2] = std::round(std::min(height * 0.22f, 160.f * dpiScale));
                constants.loupe[3] = (float)config.magnifier;
                constants.loupeMark[3] = 1.f;
                anything = true;
            } else {
                constants.loupeMark[2] = 0.f;
            }
        }

        // Performance HUD (and its warnings), in the top left corner.
        ID3D11ShaderResourceView* hudBitmap = nullptr;
        {
            std::vector<uint32_t> pixels;
            uint32_t hudWidth = 0, hudHeight = 0;
            if (m_perfHud.GetBitmap(m_hudVersion, pixels, hudWidth, hudHeight)) {
                if (hudWidth && hudHeight && (!m_hudTexture || hudWidth != m_hudWidth || hudHeight != m_hudHeight)) {
                    D3D11_TEXTURE2D_DESC desc{};
                    desc.Width = hudWidth;
                    desc.Height = hudHeight;
                    desc.MipLevels = 1;
                    desc.ArraySize = 1;
                    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                    desc.SampleDesc.Count = 1;
                    desc.Usage = D3D11_USAGE_DYNAMIC;
                    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                    desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
                    m_hudSRV.Reset();
                    m_hudTexture.Reset();
                    if (SUCCEEDED(m_ovrSubmissionDevice->CreateTexture2D(
                            &desc, nullptr, m_hudTexture.ReleaseAndGetAddressOf()))) {
                        setDebugName(m_hudTexture.Get(), "Performance HUD Texture");
                        CHECK_HRCMD(m_ovrSubmissionDevice->CreateShaderResourceView(
                            m_hudTexture.Get(), nullptr, m_hudSRV.ReleaseAndGetAddressOf()));
                    }
                }
                m_hudWidth = hudWidth;
                m_hudHeight = hudHeight;
                D3D11_MAPPED_SUBRESOURCE mapped;
                if (m_hudTexture && hudWidth && hudHeight &&
                    SUCCEEDED(m_ovrSubmissionContext->Map(m_hudTexture.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                    for (uint32_t y = 0; y < hudHeight; y++) {
                        memcpy(static_cast<uint8_t*>(mapped.pData) + (size_t)y * mapped.RowPitch,
                               pixels.data() + (size_t)y * hudWidth,
                               hudWidth * sizeof(uint32_t));
                    }
                    m_ovrSubmissionContext->Unmap(m_hudTexture.Get(), 0);
                }
            }
            if (m_hudSRV && m_hudWidth && m_hudHeight) {
                const float margin = std::round(8.f * dpiScale);
                constants.hud[0] = margin;
                constants.hud[1] = margin;
                constants.hud[2] = (float)std::min<UINT>(m_hudWidth, width > margin ? (UINT)(width - margin) : 0);
                constants.hud[3] = (float)std::min<UINT>(m_hudHeight, height > margin ? (UINT)(height - margin) : 0);
                hudBitmap = m_hudSRV.Get();
                if (constants.hud[2] > 0 && constants.hud[3] > 0) {
                    anything = true;
                }
            }
        }

        if (!anything) {
            return;
        }

        // For a D3D11 app, the submission context is the app's: save its state (restored at the end of xrEndFrame()).
        if (m_d3d11Device == m_ovrSubmissionDevice && !m_d3d11ContextState) {
            m_ovrSubmissionContext->SwapDeviceContextState(m_ovrSubmissionContextState.Get(),
                                                           m_d3d11ContextState.ReleaseAndGetAddressOf());
        }

        D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
        rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        rtvDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        ComPtr<ID3D11RenderTargetView> rtv;
        if (FAILED(m_ovrSubmissionDevice->CreateRenderTargetView(backBuffer, &rtvDesc, rtv.GetAddressOf()))) {
            return;
        }

        {
            D3D11_MAPPED_SUBRESOURCE mapped;
            CHECK_HRCMD(m_ovrSubmissionContext->Map(m_viewerOverlayConstants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
            memcpy(mapped.pData, &constants, sizeof(constants));
            m_ovrSubmissionContext->Unmap(m_viewerOverlayConstants.Get(), 0);
        }

        auto* const context = m_ovrSubmissionContext.Get();
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        context->IASetInputLayout(nullptr);
        context->VSSetShader(m_fullQuadVS.Get(), nullptr, 0);
        context->PSSetShader(m_viewerOverlayPS.Get(), nullptr, 0);
        context->PSSetConstantBuffers(0, 1, m_viewerOverlayConstants.GetAddressOf());
        context->PSSetShaderResources(0, 1, &loupeSource);
        context->PSSetShaderResources(1, 1, &hudBitmap);
        context->RSSetState(nullptr);
        context->OMSetBlendState(m_viewerOverlayBlend.Get(), nullptr, 0xffffffff);
        context->OMSetDepthStencilState(nullptr, 0);
        context->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
        D3D11_VIEWPORT viewport{};
        viewport.Width = (float)width;
        viewport.Height = (float)height;
        viewport.MaxDepth = 1.f;
        context->RSSetViewports(1, &viewport);
        context->Draw(3, 0);

        // Unbind everything, to avoid D3D validation errors.
        ID3D11ShaderResourceView* const nullSRV[] = {nullptr, nullptr};
        context->PSSetShaderResources(0, 2, nullSRV);
        ID3D11Buffer* const nullCBV[] = {nullptr};
        context->PSSetConstantBuffers(0, 1, nullCBV);
        context->OMSetRenderTargets(0, nullptr, nullptr);
        context->OMSetBlendState(nullptr, nullptr, 0xffffffff);
        context->VSSetShader(nullptr, nullptr, 0);
        context->PSSetShader(nullptr, nullptr, 0);
    }

    // Runs on the viewer window thread.
    LRESULT CALLBACK OpenXrRuntime::mirrorWindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        switch (msg) {
        case WM_MOUSEACTIVATE:
            // Clicking the viewer must never take focus away from the app.
            return MA_NOACTIVATE;

        case WM_SETCURSOR:
            // A cross over the eye panes in UI mode (the game draws its own cursor on its UI).
            if (LOWORD(lParam) == HTCLIENT && phantomhmd::UiMode::Get().IsEnabled()) {
                SetCursor(LoadCursor(nullptr, IDC_CROSS));
                return TRUE;
            }
            break;

        case WM_SIZING:
            constrainSizing(hwnd, wParam, reinterpret_cast<RECT*>(lParam));
            return TRUE;

        case WM_SIZE:
            updateClientSize(hwnd);
            return 0;

        case WM_EXITSIZEMOVE:
            savePlacement(hwnd);
            return 0;

        case WM_DPICHANGED: {
            const RECT* suggested = reinterpret_cast<RECT*>(lParam);
            SetWindowPos(hwnd,
                         nullptr,
                         suggested->left,
                         suggested->top,
                         suggested->right - suggested->left,
                         suggested->bottom - suggested->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }

        case WM_ERASEBKGND:
            // The swapchain covers the whole client area.
            return 1;

        case WM_INITMENU: {
            const HMENU menu = reinterpret_cast<HMENU>(wParam);
            const auto setLabel = [menu](UINT command, const char* name, phantomhmd::Hotkey hotkey) {
                const std::wstring label =
                    xr::utf8_to_wide(fmt::format("{}\t{}", name, phantomhmd::DescribeHotkey(hotkey)));
                ModifyMenuW(menu, command, MF_BYCOMMAND | MF_STRING, command, label.c_str());
            };
            setLabel(k_settingsPanelCommand, "Settings panel", phantomhmd::Hotkey::Panel);
            setLabel(k_captureCommand, "Capture", phantomhmd::Hotkey::Capture);
            setLabel(k_perfHudCommand, "Performance HUD", phantomhmd::Hotkey::PerfHud);
            setLabel(k_uiModeCommand, "UI mode", phantomhmd::Hotkey::UiMode);
            CheckMenuItem(menu,
                          k_uiModeCommand,
                          MF_BYCOMMAND | (phantomhmd::UiMode::Get().IsEnabled() ? MF_CHECKED : MF_UNCHECKED));
            break;
        }

        case WM_SYSCOMMAND:
            if ((wParam & 0xFFF0) == k_settingsPanelCommand) {
                m_settingsPanel.Toggle();
                return 0;
            }
            if ((wParam & 0xFFF0) == k_captureCommand) {
                m_capture.Request();
                return 0;
            }
            if ((wParam & 0xFFF0) == k_uiModeCommand) {
                phantomhmd::UiMode::Get().Toggle();
                return 0;
            }
            if ((wParam & 0xFFF0) == k_perfHudCommand) {
                m_perfHud.Toggle();
                m_perfHud.Store();
                phantomhmd::Settings::Get().Save();
                return 0;
            }
            break;

        case WM_TIMER:
            if (wParam == k_titleTimerId) {
                std::string title =
                    fmt::format(RUNTIME_PRETTY_NAME " - {} ({} FPS)", m_applicationName.c_str(), g_fps.load());
                if (m_emulatedGaze.IsRunning()) {
                    title += " - " + m_emulatedGaze.GetStatus();
                }
                const std::string inspection = m_inspection.GetStatus();
                if (!inspection.empty()) {
                    title += " - " + inspection;
                }
                const std::string uiMode = phantomhmd::UiMode::Get().GetStatus();
                if (!uiMode.empty()) {
                    title += " - " + uiMode;
                }
                // Only when it changed, to avoid redrawing the caption 4 times a second.
                char current[512]{};
                GetWindowTextA(hwnd, current, (int)std::size(current));
                if (title != current) {
                    SetWindowTextA(hwnd, title.c_str());
                }

                // The performance HUD's bitmap (just the warnings and the capture status while it is off).
                const bool full = m_perfHud.IsEnabled();
                std::vector<float> intervals;
                std::vector<bool> missed;
                if (full) {
                    m_frameStats.GetRecentIntervals(k_hudGraphFrames, intervals, missed);
                }
                const float refreshRate = m_frameStats.GetSummary().refreshRate;
                m_perfHud.Render(getPerfHudLines(full),
                                 intervals,
                                 missed,
                                 refreshRate > 0 ? 1000.f / refreshRate : 0.f,
                                 std::max(1.f, GetDpiForWindow(hwnd) / 96.f));
            }
            return 0;

        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;

        case WM_DESTROY:
            KillTimer(hwnd, k_titleTimerId);
            PostQuitMessage(0);
            return 0;
        }

        return DefWindowProc(hwnd, msg, wParam, lParam);
    }

} // namespace virtualdesktop_openxr

#endif // PHANTOM_HMD
