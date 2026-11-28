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

            // The window menu opens the settings panel.
            if (HMENU menu = GetSystemMenu(hwnd, FALSE)) {
                AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                AppendMenuW(menu, MF_STRING, k_settingsPanelCommand, L"Settings panel\tP while looking");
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

            // Free resources ASAP.
            {
                std::unique_lock lock(m_mirrorWindowMutex);
                m_mirrorWindowSwapchain.Reset();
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
            // DO_NOT_WAIT: if the desktop compositor is behind (eg: 60 Hz desktop, 90 Hz app), drop this frame rather
            // than blocking the app's frame loop.
            m_mirrorWindowSwapchain->Present(0, DXGI_PRESENT_DO_NOT_WAIT);
        }

        TraceLoggingWriteStop(presentMirrorWindow, "PresentMirrorWindow");
    }

    // Runs on the viewer window thread.
    LRESULT CALLBACK OpenXrRuntime::mirrorWindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        switch (msg) {
        case WM_MOUSEACTIVATE:
            // Clicking the viewer must never take focus away from the app.
            return MA_NOACTIVATE;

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

        case WM_SYSCOMMAND:
            if ((wParam & 0xFFF0) == k_settingsPanelCommand) {
                m_settingsPanel.Toggle();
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
                // Only when it changed, to avoid redrawing the caption 4 times a second.
                char current[512]{};
                GetWindowTextA(hwnd, current, (int)std::size(current));
                if (title != current) {
                    SetWindowTextA(hwnd, title.c_str());
                }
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
