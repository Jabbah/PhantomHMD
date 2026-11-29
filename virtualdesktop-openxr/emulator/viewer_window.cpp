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
// - Shows OVRNull's mirror texture (both eyes side by side) per the viewer layout and zoom (viewer_layout.h): both
//   eyes side by side or stacked, or one eye, zoomed in. The mirror texture is drawn larger when zoomed, so the zoomed
//   image stays sharp.
// - The window can have any shape (the eye panes are letterboxed in it) and be maximized; it has no taskbar button.
// - First placement is beside the game window. Once the user moves or resizes the viewer, its placement is saved in
//   settings.json and reused.
// - Its window menu (right-click the title bar) opens the settings panel, which can also be docked in the viewer.
// - The app gets the keyboard focus when the viewer opens (a game started from a launcher may not have it), and when
//   the viewer is clicked or moved (viewer_focus_app, default 1), so its keys work without clicking its own window
//   first. While it doesn't have it, a warning says so (viewer_focus_warning, default 1).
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
        // The layout submenu (one item per layout, 0x0100 + 0x10 * layout) and the zoom items.
        constexpr UINT k_layoutCommandBase = 0x0100;
        constexpr UINT k_zoomInCommand = 0x0200;
        constexpr UINT k_zoomOutCommand = 0x0210;
        constexpr UINT k_zoomResetCommand = 0x0220;
        // Frames in the HUD's graph.
        constexpr size_t k_hudGraphFrames = 240;
        // A normal (not tool) window, for the maximize button; owned by a hidden window, which keeps it out of the
        // taskbar and Alt+Tab.
        constexpr DWORD k_viewerStyle = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_MAXIMIZEBOX;
        constexpr DWORD k_viewerExStyle = WS_EX_TOPMOST | WS_EX_NOACTIVATE;
        constexpr UINT_PTR k_titleTimerId = 1;
        // Gives the app the focus once it has a window, for a while after the viewer opens.
        constexpr UINT_PTR k_focusTimerId = 2;
        constexpr UINT k_focusPeriodMs = 250;
        constexpr ULONGLONG k_focusForMs = 10000;
        // Often enough for the gaze status in the title to follow the hotkeys.
        constexpr UINT k_titlePeriodMs = 250;
        constexpr LONG k_minClientHeight = 120;

        // Shared between the window thread (writer) and the frame thread (reader).
        std::atomic<LONG> g_clientWidth{0};
        std::atomic<LONG> g_clientHeight{0};
        // Written by the frame thread, read by the window thread for the title.
        std::atomic<uint32_t> g_fps{0};
        // Width / height of one eye's view (for the default placement).
        std::atomic<float> g_eyeAspect{1.f};
        // The window menu's layout submenu (window thread).
        HMENU g_layoutMenu = nullptr;

        // Width / height of the eye panes for the current layout (the client area can have any other shape).
        float getAspect() {
            return phantomhmd::GetViewerAspect(phantomhmd::ViewerView::Get().GetLayout(), g_eyeAspect);
        }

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
            return rect.right - rect.left >= k_minClientHeight / 2 && rect.bottom - rect.top >= k_minClientHeight &&
                   MonitorFromRect(&rect, MONITOR_DEFAULTTONULL);
        }

        void savePlacement(HWND hwnd) {
            RECT rect{};
            // Maximized or minimized: keep the saved normal placement (viewer_maximized says it is maximized).
            if (IsZoomed(hwnd) || IsIconic(hwnd) || !GetWindowRect(hwnd, &rect)) {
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

        // Saved when it changes, restored at the next start.
        bool g_maximized = false;
        void saveMaximized(bool maximized) {
            if (maximized == g_maximized) {
                return;
            }
            g_maximized = maximized;
            phantomhmd::Settings::Get().SetNumber("viewer_maximized", maximized ? 1.f : 0.f);
            phantomhmd::Settings::Get().Save();
            Log("Viewer %s\n", maximized ? "maximized" : "restored from maximized");
        }

        // Maximizing or restoring activates the window, which would take the keyboard from the app: give it back.
        template <typename F>
        void keepForeground(HWND hwnd, F&& f) {
            const HWND previous = GetForegroundWindow();
            f();
            if (previous && previous != hwnd && GetForegroundWindow() == hwnd && IsWindow(previous)) {
                SetForegroundWindow(previous);
            }
        }

        bool focusAppEnabled() {
            return phantomhmd::Settings::Get().GetNumber("viewer_focus_app", 1.f) != 0.f;
        }

        // For k_focusForMs after the viewer opens, the app gets the focus whenever it doesn't have it (a launcher can
        // keep it, or take it back), unless the focus moved after the user's own input (they switched away).
        ULONGLONG g_focusUntil = 0;
        bool g_focusHad = false;
        DWORD g_focusInputTime = 0;
        void focusAppAtStart(HWND hwnd) {
            LASTINPUTINFO input{sizeof(input)};
            GetLastInputInfo(&input);
            const bool expired = GetTickCount64() >= g_focusUntil;
            if (phantomhmd::UiMode::AppHasFocus()) {
                g_focusHad = true;
                g_focusInputTime = input.dwTime;
            } else if (g_focusHad && input.dwTime != g_focusInputTime) {
                Log("Viewer: the app's window lost the keyboard focus after user input; left as is\n");
                KillTimer(hwnd, k_focusTimerId);
                return;
            } else if (!expired && phantomhmd::UiMode::FocusApp()) {
                Log("Viewer: gave the app's window the keyboard focus\n");
                g_focusHad = true;
                g_focusInputTime = input.dwTime;
            }
            if (expired) {
                if (!g_focusHad) {
                    Log("Viewer: could not give the app's window the keyboard focus\n");
                }
                KillTimer(hwnd, k_focusTimerId);
            }
        }

        // A click on the viewer (or one UI mode sent to the app): the app should get the keys that follow.
        void focusAppOnClick() {
            if (focusAppEnabled() && !phantomhmd::UiMode::AppHasFocus() && phantomhmd::UiMode::FocusApp()) {
                Log("Viewer clicked: gave the app's window the keyboard focus\n");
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
            float reticleClip[2][4];
        };

        struct ViewerBlitConstants {
            float pane[2][4];
            float source[2][4];
            float bounds[2][4];
            float count[4];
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
        // The panes show the eye's FOV linearly in tangent space: that is its aspect ratio.
        const XrFovf& fov = m_cachedEyeFov[xr::StereoView::Left];
        const float tanWidth = tan(fov.angleRight) - tan(fov.angleLeft), tanHeight = tan(fov.angleUp) - tan(fov.angleDown);
        g_eyeAspect = tanWidth > 0 && tanHeight > 0 ? tanWidth / tanHeight : 1.f;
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
            // The hidden owner (see k_viewerStyle).
            const HWND owner = CreateWindowExW(
                0, L"STATIC", L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, wndClassEx.hInstance, nullptr);

            // Create hidden first, so the real frame size (which depends on DPI) can be measured before placing it.
            HWND hwnd = CreateWindowExW(k_viewerExStyle,
                                        k_viewerClassName,
                                        xr::utf8_to_wide(title).c_str(),
                                        k_viewerStyle,
                                        CW_USEDEFAULT,
                                        CW_USEDEFAULT,
                                        640,
                                        360,
                                        owner,
                                        nullptr,
                                        wndClassEx.hInstance,
                                        nullptr);
            CHECK_MSG(hwnd, "Failed to CreateWindowExW()");

            RECT placement{};
            const bool restored = loadPlacement(placement);
            if (!restored) {
                placement = getDefaultPlacement(hwnd, getAspect());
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
            m_settingsPanel.SetViewerWindow(hwnd);

            // The window menu opens the settings panel.
            if (HMENU menu = GetSystemMenu(hwnd, FALSE)) {
                AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                // The key names are filled in when the menu opens (WM_INITMENU), as the hotkeys can change.
                AppendMenuW(menu, MF_STRING, k_settingsPanelCommand, L"Settings panel");
                AppendMenuW(menu, MF_STRING, k_captureCommand, L"Capture");
                AppendMenuW(menu, MF_STRING, k_perfHudCommand, L"Performance HUD");
                AppendMenuW(menu, MF_STRING, k_uiModeCommand, L"UI mode");
                if (HMENU layoutMenu = g_layoutMenu = CreatePopupMenu()) {
                    for (uint32_t i = 0; i < (uint32_t)phantomhmd::ViewerLayout::Count; i++) {
                        AppendMenuW(layoutMenu,
                                    MF_STRING,
                                    k_layoutCommandBase + 0x10 * i,
                                    xr::utf8_to_wide(phantomhmd::DescribeViewerLayout((phantomhmd::ViewerLayout)i))
                                        .c_str());
                    }
                    AppendMenuW(layoutMenu, MF_SEPARATOR, 0, nullptr);
                    AppendMenuW(layoutMenu, MF_STRING, k_zoomInCommand, L"Zoom in");
                    AppendMenuW(layoutMenu, MF_STRING, k_zoomOutCommand, L"Zoom out");
                    AppendMenuW(layoutMenu, MF_STRING, k_zoomResetCommand, L"Reset zoom");
                    AppendMenuW(menu, MF_POPUP, (UINT_PTR)layoutMenu, L"Layout and zoom");
                }
            }

            // Show without taking focus from the app.
            ShowWindow(hwnd, SW_SHOWNOACTIVATE);
            g_maximized = false;
            if (restored && phantomhmd::Settings::Get().GetNumber("viewer_maximized", 0.f) != 0.f) {
                // On the monitor of its normal placement.
                keepForeground(hwnd, [&] { ShowWindow(hwnd, SW_MAXIMIZE); });
                g_maximized = true;
                Log("Viewer window maximized (viewer_maximized)\n");
            }
            SetTimer(hwnd, k_titleTimerId, k_titlePeriodMs, nullptr);
            if (focusAppEnabled()) {
                g_focusUntil = GetTickCount64() + k_focusForMs;
                g_focusHad = false;
                SetTimer(hwnd, k_focusTimerId, k_focusPeriodMs, nullptr);
                focusAppAtStart(hwnd);
            }

            MSG msg;
            while (GetMessage(&msg, nullptr, 0, 0) > 0) {
                TranslateMessage(&msg);
                DispatchMessage(&msg);
            }

            m_emulatedGaze.SetViewerWindow(nullptr);
            phantomhmd::UiMode::Get().SetViewerWindow(nullptr);
            m_settingsPanel.SetViewerWindow(nullptr);
            if (owner) {
                DestroyWindow(owner);
            }

            // Free resources ASAP.
            {
                std::unique_lock lock(m_mirrorWindowMutex);
                m_mirrorWindowSwapchain.Reset();
                m_mirrorBlitSRV.Reset();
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

        // The back buffers follow the window's size, every frame it changes (the image is letterboxed in it).
        {
            DXGI_SWAP_CHAIN_DESC1 swapchainDesc{};
            m_mirrorWindowSwapchain->GetDesc1(&swapchainDesc);
            if (swapchainDesc.Width != width || swapchainDesc.Height != height) {
                if (FAILED(m_mirrorWindowSwapchain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0))) {
                    return;
                }
            }
        }

        // (Re)create the mirror texture on first use, when the panes' size or the zoom changes it, or when the
        // sRGB-ness of the app's layer changes. At 1x it is exactly the panes' size, so it is drawn 1:1; zoomed in,
        // sizes within a margin of the target are kept, so dragging the zoom slider (or the window's edge) doesn't
        // recreate it every frame. Until a new one is created, the current one is drawn (filtered) into the new size.
        UINT mirrorWidth = 0, mirrorHeight = 0;
        getViewerMirrorSize(width, height, mirrorWidth, mirrorHeight);
        bool needNewMirror = !m_mirrorTexture;
        if (m_mirrorTexture) {
            D3D11_TEXTURE2D_DESC mirrorDesc;
            m_mirrorTexture->GetDesc(&mirrorDesc);
            const bool sizeOk = phantomhmd::ViewerView::Get().GetZoom() <= 1.f
                                    ? mirrorDesc.Width == mirrorWidth && mirrorDesc.Height == mirrorHeight
                                    : mirrorDesc.Width >= mirrorWidth * 0.9f && mirrorDesc.Width <= mirrorWidth * 1.5f &&
                                          mirrorDesc.Height >= mirrorHeight * 0.9f &&
                                          mirrorDesc.Height <= mirrorHeight * 1.5f;
            needNewMirror = !sizeOk || isSRGBFormat(mirrorDesc.Format) != preferSRGB;
        }

        if (m_mirrorTexture) {
            TraceLocalActivity(presentMirrorWindow);
            TraceLoggingWriteStart(presentMirrorWindow, "PresentMirrorWindow");

            // Let those fail silently so we never crash or stall the application.
            ComPtr<ID3D11Texture2D> backBuffer;
            if (SUCCEEDED(m_mirrorWindowSwapchain->GetBuffer(0, IID_PPV_ARGS(backBuffer.ReleaseAndGetAddressOf())))) {
                drawViewerImage(backBuffer.Get(), width, height);
                drawViewerOverlays(backBuffer.Get(), width, height);
                if (m_captureThisFrame) {
                    captureViewerImage(backBuffer.Get(), width, height);
                }
                backBuffer.Reset();
                // DO_NOT_WAIT: if the desktop compositor is behind (eg: 60 Hz desktop, 90 Hz app), drop this frame
                // rather than blocking the app's frame loop.
                m_mirrorWindowSwapchain->Present(0, DXGI_PRESENT_DO_NOT_WAIT);
            }

            TraceLoggingWriteStop(presentMirrorWindow, "PresentMirrorWindow");
        }

        if (needNewMirror) {
            TraceLoggingWrite(g_traceProvider,
                              "MirrorWindow",
                              TLArg(width, "Width"),
                              TLArg(height, "Height"),
                              TLArg(mirrorWidth, "MirrorWidth"),
                              TLArg(mirrorHeight, "MirrorHeight"));

            m_mirrorBlitSRV.Reset();
            m_mirrorSRV.Reset();
            m_mirrorCopy.Reset();
            m_mirrorTexture.Reset();
            if (m_ovrMirrorSwapChain) {
                ovr_DestroyMirrorTexture(m_ovrSession, m_ovrMirrorSwapChain);
                m_ovrMirrorSwapChain = nullptr;
            }

            ovrMirrorTextureDesc mirrorDesc{};
            mirrorDesc.Format = preferSRGB ? OVR_FORMAT_R8G8B8A8_UNORM_SRGB : OVR_FORMAT_R8G8B8A8_UNORM;
            mirrorDesc.Width = mirrorWidth;
            mirrorDesc.Height = mirrorHeight;
            mirrorDesc.MirrorOptions = ovrMirrorOption_Default;
            CHECK_OVRCMD(ovr_CreateMirrorTextureWithOptionsDX(
                m_ovrSession, m_ovrSubmissionDevice.Get(), &mirrorDesc, &m_ovrMirrorSwapChain));
            CHECK_OVRCMD(ovr_GetMirrorTextureBufferDX(
                m_ovrSession, m_ovrMirrorSwapChain, IID_PPV_ARGS(m_mirrorTexture.ReleaseAndGetAddressOf())));
            // The new mirror texture is drawn into from the next ovr_EndFrame().
        }
    }

    // Each eye's whole image is drawn at the scale its pane shows it (the 1x pane's size times the zoom), so there is a
    // mirror pixel per viewer pixel (at 1x exactly); but no larger than the eye's own image (the composited image in a quad views session) unless that is
    // smaller than the pane.
    void OpenXrRuntime::getViewerMirrorSize(UINT width, UINT height, UINT& mirrorWidth, UINT& mirrorHeight) const {
        const phantomhmd::ViewerView& view = phantomhmd::ViewerView::Get();
        const phantomhmd::ViewerLayout layout = view.GetLayout();
        const float zoom = view.GetZoom();
        mirrorWidth = width;
        mirrorHeight = height;
        const phantomhmd::ViewerPanes panes =
            phantomhmd::ViewerPanes::Make((float)width, (float)height, layout, zoom, m_cachedEyeFov);
        if (!panes.count) {
            return;
        }
        const phantomhmd::ViewerPane& pane = panes.panes[0];
        // The eye's whole image at the pane's scale (the pane may show only part of it, and not in its aspect ratio).
        const XrFovf& fov = m_cachedEyeFov[pane.eye];
        float eyeWidth = pane.width * (tan(fov.angleRight) - tan(fov.angleLeft)) / std::max(1e-6f, pane.right - pane.left);
        float eyeHeight = pane.height * (tan(fov.angleUp) - tan(fov.angleDown)) / std::max(1e-6f, pane.up - pane.down);
        float sourceWidth = (float)m_cachedEyeInfo[xr::StereoView::Left].DistortedViewport.Size.w;
        for (const auto& info : m_quadInspectInfo) {
            if (m_isQuadSession && info.valid) {
                sourceWidth = std::max(sourceWidth, (float)info.size.w);
            }
        }
        // D3D11's largest texture is 16384 wide: both eyes.
        const float limit = std::min(8192.f, std::max(sourceWidth, pane.width));
        if (eyeWidth > limit) {
            eyeHeight *= limit / eyeWidth;
            eyeWidth = limit;
        }
        if (eyeHeight > 16384.f) {
            eyeWidth *= 16384.f / eyeHeight;
            eyeHeight = 16384.f;
        }
        mirrorWidth = std::max(2u, 2 * (UINT)std::lround(eyeWidth));
        mirrorHeight = std::max(1u, (UINT)std::lround(eyeHeight));
    }

    // Called from updateMirrorWindow() (frame thread, mirror mutex held): draws each eye pane from its part of the
    // mirror texture (filtered, unless it is drawn 1:1), and black around them.
    void OpenXrRuntime::drawViewerImage(ID3D11Texture2D* backBuffer, UINT width, UINT height) {
        D3D11_TEXTURE2D_DESC mirrorDesc;
        m_mirrorTexture->GetDesc(&mirrorDesc);
        if (!m_viewerBlitPS) {
            if (mirrorDesc.Width == width && mirrorDesc.Height == height) {
                m_ovrSubmissionContext->CopyResource(backBuffer, m_mirrorTexture.Get());
            }
            return;
        }

        // Read and write in the mirror texture's encoding: an sRGB image is filtered as linear values and encoded back.
        const bool srgb = isSRGBFormat(mirrorDesc.Format);
        if (!m_mirrorBlitSRV) {
            if (FAILED(m_ovrSubmissionDevice->CreateShaderResourceView(
                    m_mirrorTexture.Get(), nullptr, m_mirrorBlitSRV.ReleaseAndGetAddressOf()))) {
                return;
            }
        }
        D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
        rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        rtvDesc.Format = srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
        ComPtr<ID3D11RenderTargetView> rtv;
        if (FAILED(m_ovrSubmissionDevice->CreateRenderTargetView(backBuffer, &rtvDesc, rtv.GetAddressOf()))) {
            return;
        }

        const phantomhmd::ViewerPanes panes = phantomhmd::ViewerPanes::Make((float)width, (float)height, m_cachedEyeFov);
        ViewerBlitConstants constants{};
        constants.count[0] = (float)panes.count;
        for (uint32_t i = 0; i < panes.count; i++) {
            const phantomhmd::ViewerPane& pane = panes.panes[i];
            const XrFovf& fov = m_cachedEyeFov[pane.eye];
            const float left = tan(fov.angleLeft), right = tan(fov.angleRight);
            const float up = tan(fov.angleUp), down = tan(fov.angleDown);
            // OVRNull draws the eye's whole FOV in its half of the mirror texture.
            const float u0 = pane.eye * 0.5f;
            constants.pane[i][0] = pane.x;
            constants.pane[i][1] = pane.y;
            constants.pane[i][2] = pane.width;
            constants.pane[i][3] = pane.height;
            constants.source[i][0] = u0 + (pane.left - left) / (right - left) * 0.5f;
            constants.source[i][1] = (up - pane.up) / (up - down);
            constants.source[i][2] = (pane.right - pane.left) / (right - left) * 0.5f;
            constants.source[i][3] = (pane.up - pane.down) / (up - down);
            constants.bounds[i][0] = u0 + 0.5f / mirrorDesc.Width;
            constants.bounds[i][1] = 0.5f / mirrorDesc.Height;
            constants.bounds[i][2] = u0 + 0.5f - 0.5f / mirrorDesc.Width;
            constants.bounds[i][3] = 1.f - 0.5f / mirrorDesc.Height;
        }

        // For a D3D11 app, the submission context is the app's: save its state (restored at the end of xrEndFrame()).
        if (m_d3d11Device == m_ovrSubmissionDevice && !m_d3d11ContextState) {
            m_ovrSubmissionContext->SwapDeviceContextState(m_ovrSubmissionContextState.Get(),
                                                           m_d3d11ContextState.ReleaseAndGetAddressOf());
        }

        auto* const context = m_ovrSubmissionContext.Get();
        {
            D3D11_MAPPED_SUBRESOURCE mapped;
            CHECK_HRCMD(context->Map(m_viewerBlitConstants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
            memcpy(mapped.pData, &constants, sizeof(constants));
            context->Unmap(m_viewerBlitConstants.Get(), 0);
        }
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        context->IASetInputLayout(nullptr);
        context->VSSetShader(m_fullQuadVS.Get(), nullptr, 0);
        context->PSSetShader(m_viewerBlitPS.Get(), nullptr, 0);
        context->PSSetConstantBuffers(0, 1, m_viewerBlitConstants.GetAddressOf());
        context->PSSetShaderResources(0, 1, m_mirrorBlitSRV.GetAddressOf());
        context->PSSetSamplers(0, 1, m_linearClampSampler.GetAddressOf());
        context->RSSetState(nullptr);
        context->OMSetBlendState(nullptr, nullptr, 0xffffffff);
        context->OMSetDepthStencilState(nullptr, 0);
        context->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
        D3D11_VIEWPORT viewport{};
        viewport.Width = (float)width;
        viewport.Height = (float)height;
        viewport.MaxDepth = 1.f;
        context->RSSetViewports(1, &viewport);
        context->Draw(3, 0);

        ID3D11ShaderResourceView* const nullSRV[] = {nullptr};
        context->PSSetShaderResources(0, 1, nullSRV);
        ID3D11Buffer* const nullCBV[] = {nullptr};
        context->PSSetConstantBuffers(0, 1, nullCBV);
        ID3D11SamplerState* const nullSampler[] = {nullptr};
        context->PSSetSamplers(0, 1, nullSampler);
        context->OMSetRenderTargets(0, nullptr, nullptr);
        context->VSSetShader(nullptr, nullptr, 0);
        context->PSSetShader(nullptr, nullptr, 0);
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

        const phantomhmd::ViewerPanes panes = phantomhmd::ViewerPanes::Make((float)width, (float)height, m_cachedEyeFov);

        ViewerOverlayConstants constants{};
        constants.scale[0] = dpiScale;
        bool anything = false;

        // Gaze reticle, on each eye pane (the gaze is one direction in view space; a canted eye's pane is turned).
        XrVector2f gaze{};
        if (config.reticle && m_emulatedGaze.IsRunning() && m_emulatedGaze.GetGaze(gaze)) {
            for (uint32_t i = 0; i < panes.count; i++) {
                const phantomhmd::ViewerPane& pane = panes.panes[i];
                const float yaw = getEyeYawAngle(pane.eye);
                if (std::abs(gaze.x - yaw) >= (float)M_PI_2 || std::abs(gaze.y) >= (float)M_PI_2) {
                    continue;
                }
                const XrVector2f centre = pane.ToClient(tan(gaze.x - yaw), tan(gaze.y));
                constants.reticle[i][0] = centre.x;
                constants.reticle[i][1] = centre.y;
                constants.reticle[i][2] = 10.f * dpiScale;
                constants.reticle[i][3] = 1.f;
                constants.reticleClip[i][0] = pane.x;
                constants.reticleClip[i][1] = pane.y;
                constants.reticleClip[i][2] = pane.width;
                constants.reticleClip[i][3] = pane.height;
                anything = true;
            }
        }

        // Magnifier, at the cursor when it is over the viewer.
        ID3D11ShaderResourceView* loupeSource = nullptr;
        POINT cursor{};
        // The frame thread is the app's: UI mode would report the game's cursor to it.
        const phantomhmd::ViewerPane* cursorPane = nullptr;
        if (config.magnifier && phantomhmd::UiMode::GetRealCursorPos(&cursor) && ScreenToClient(m_mirrorWindowHwnd, &cursor) &&
            (cursorPane = panes.At(cursor.x + 0.5f, cursor.y + 0.5f))) {
            const phantomhmd::ViewerPane& pane = *cursorPane;
            const uint32_t eye = pane.eye;
            const XrVector2f cursorPoint{cursor.x + 0.5f, cursor.y + 0.5f};
            XrVector2f focus = cursorPoint;
            const QuadInspectInfo& info = m_quadInspectInfo[eye];
            const bool quad = m_isQuadSession && info.valid && info.srv;

            if (config.magnifierAtEdge && quad) {
                // The inset's rectangle in the pane (the inner and outer views of an eye share its orientation).
                const XrVector2f topLeft = pane.ToClient(tan(info.innerFov.angleLeft), tan(info.innerFov.angleUp));
                const XrVector2f bottomRight = pane.ToClient(tan(info.innerFov.angleRight), tan(info.innerFov.angleDown));
                focus = nearestOnEdge(cursorPoint, topLeft.x, topLeft.y, bottomRight.x, bottomRight.y);
                constants.loupeMark[0] = focus.x;
                constants.loupeMark[1] = focus.y;
                constants.loupeMark[2] = 1.f;
            }

            if (quad) {
                // The composited image, which covers the outer view's FOV at the inner views' pixel density.
                const XrVector2f tangent = pane.ToTangent(focus.x, focus.y);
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
                // The focus point in the mirror texture, where OVRNull drew the eye's whole FOV in its half.
                D3D11_TEXTURE2D_DESC mirrorDesc;
                m_mirrorTexture->GetDesc(&mirrorDesc);
                const XrFovf& fov = m_cachedEyeFov[eye];
                const XrVector2f tangent = pane.ToTangent(focus.x, focus.y);
                const float left = tan(fov.angleLeft), right = tan(fov.angleRight);
                const float up = tan(fov.angleUp), down = tan(fov.angleDown);
                const float halfWidth = mirrorDesc.Width / 2.f;
                constants.loupeSource[0] = eye * halfWidth + (tangent.x - left) / (right - left) * halfWidth;
                constants.loupeSource[1] = (up - tangent.y) / (up - down) * mirrorDesc.Height;
                constants.loupeSource[2] = (float)mirrorDesc.Width;
                constants.loupeSource[3] = (float)mirrorDesc.Height;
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

        case WM_GETMINMAXINFO: {
            // Any size (the eye panes are letterboxed in it), but not too small to use.
            const SIZE frame = getFrameSize(hwnd);
            auto* const info = reinterpret_cast<MINMAXINFO*>(lParam);
            info->ptMinTrackSize.x = std::max(info->ptMinTrackSize.x, k_minClientHeight + frame.cx);
            info->ptMinTrackSize.y = std::max(info->ptMinTrackSize.y, k_minClientHeight + frame.cy);
            return 0;
        }

        case WM_SIZE:
            updateClientSize(hwnd);
            if (wParam == SIZE_MAXIMIZED || wParam == SIZE_RESTORED) {
                saveMaximized(wParam == SIZE_MAXIMIZED);
            }
            return 0;

        case WM_EXITSIZEMOVE:
            // Moving or resizing the viewer (or a click on its caption) counts as a click on it.
            savePlacement(hwnd);
            focusAppOnClick();
            return 0;

        case WM_WINDOWPOSCHANGED: {
            // DefWindowProc() sends WM_SIZE and WM_MOVE. A docked panel follows the viewer, and any panel stays above it.
            const LRESULT result = DefWindowProc(hwnd, msg, wParam, lParam);
            m_settingsPanel.OnViewerChanged();
            return result;
        }

        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN:
        case WM_MBUTTONDOWN:
        case WM_XBUTTONDOWN:
        case phantomhmd::k_viewerClickedMessage:
            focusAppOnClick();
            break;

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
            const phantomhmd::ViewerView& view = phantomhmd::ViewerView::Get();
            const UINT layoutCount = (UINT)phantomhmd::ViewerLayout::Count;
            CheckMenuRadioItem(g_layoutMenu,
                               k_layoutCommandBase,
                               k_layoutCommandBase + 0x10 * (layoutCount - 1),
                               k_layoutCommandBase + 0x10 * (UINT)view.GetLayout(),
                               MF_BYCOMMAND);
            setLabel(k_zoomInCommand, fmt::format("Zoom in ({:.1f}x)", view.GetZoom()).c_str(), phantomhmd::Hotkey::ZoomIn);
            setLabel(k_zoomOutCommand, "Zoom out", phantomhmd::Hotkey::ZoomOut);
            setLabel(k_zoomResetCommand, "Reset zoom", phantomhmd::Hotkey::ZoomReset);
            EnableMenuItem(menu, k_zoomInCommand, MF_BYCOMMAND | (view.GetZoom() < phantomhmd::k_viewerMaxZoom ? MF_ENABLED : MF_GRAYED));
            EnableMenuItem(menu, k_zoomOutCommand, MF_BYCOMMAND | (view.GetZoom() > 1.f ? MF_ENABLED : MF_GRAYED));
            EnableMenuItem(menu, k_zoomResetCommand, MF_BYCOMMAND | (view.GetZoom() > 1.f ? MF_ENABLED : MF_GRAYED));
            break;
        }

        case WM_SYSCOMMAND:
            // The maximize button, a double click on the title bar, and restoring.
            if ((wParam & 0xFFF0) == SC_MAXIMIZE || (wParam & 0xFFF0) == SC_RESTORE) {
                LRESULT result = 0;
                keepForeground(hwnd, [&] { result = DefWindowProc(hwnd, msg, wParam, lParam); });
                return result;
            }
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
            if ((wParam & 0xFFF0) >= k_layoutCommandBase &&
                (wParam & 0xFFF0) < k_layoutCommandBase + 0x10 * (UINT)phantomhmd::ViewerLayout::Count) {
                phantomhmd::ViewerView::Get().SetLayout(
                    (phantomhmd::ViewerLayout)(((wParam & 0xFFF0) - k_layoutCommandBase) / 0x10));
                return 0;
            }
            if ((wParam & 0xFFF0) == k_zoomInCommand) {
                phantomhmd::ViewerView::Get().ZoomBy(1.f);
                return 0;
            }
            if ((wParam & 0xFFF0) == k_zoomOutCommand) {
                phantomhmd::ViewerView::Get().ZoomBy(-1.f);
                return 0;
            }
            if ((wParam & 0xFFF0) == k_zoomResetCommand) {
                phantomhmd::ViewerView::Get().ResetZoom();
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
            if (wParam == k_focusTimerId) {
                focusAppAtStart(hwnd);
            }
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
                const std::string layout = phantomhmd::ViewerView::Get().GetStatus();
                if (!layout.empty()) {
                    title += " - " + layout;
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
            KillTimer(hwnd, k_focusTimerId);
            PostQuitMessage(0);
            return 0;
        }

        return DefWindowProc(hwnd, msg, wParam, lParam);
    }

} // namespace virtualdesktop_openxr

#endif // PHANTOM_HMD
