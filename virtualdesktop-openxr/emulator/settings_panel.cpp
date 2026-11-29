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

#include <shellapi.h>

#include <imgui.h>
#include <backends/imgui_impl_dx11.h>
#include <backends/imgui_impl_win32.h>

#include "settings_panel.h"
#include "ui_mode.h"
#include "viewer_layout.h"
#include "settings.h"
#include "log.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace phantomhmd {

    using namespace virtualdesktop_openxr::log;

    namespace {

        constexpr wchar_t k_className[] = L"PhantomHMDSettingsPanel";
        constexpr DWORD k_style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME;
        // Docked in the viewer: no frame.
        constexpr DWORD k_dockedStyle = WS_POPUP;
        constexpr DWORD k_styleMask = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME;
        constexpr DWORD k_exStyle = WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
        constexpr UINT WM_PANEL_TOGGLE = WM_APP + 1;
        constexpr UINT WM_PANEL_QUIT = WM_APP + 2;
        constexpr UINT WM_PANEL_VIEWER = WM_APP + 3;
        // Logical (96 dpi) sizes of the docked panel (its height is the viewer's) and of its collapsed tab.
        constexpr int k_dockedWidth = 440;
        constexpr int k_tabWidth = 30;
        constexpr int k_tabHeight = 90;
        // Logical (96 dpi) size of a new panel. Once the contents are laid out, a new panel's height
        // fits them (capped to the work area).
        constexpr int k_defaultWidth = 480;
        constexpr int k_defaultHeight = 1100;
        // Saving waits for the edits to settle (eg: while dragging a slider).
        constexpr double k_saveDelaySeconds = 0.5;
        constexpr DWORD k_framePeriodMs = 33;

        LONGLONG Now() {
            LARGE_INTEGER now{};
            QueryPerformanceCounter(&now);
            return now.QuadPart;
        }

        LONGLONG SecondsToQpc(double seconds) {
            LARGE_INTEGER frequency{};
            QueryPerformanceFrequency(&frequency);
            return (LONGLONG)(seconds * frequency.QuadPart);
        }

        void HelpMarker(const char* text) {
            ImGui::SameLine();
            ImGui::TextDisabled("(?)");
            if (ImGui::BeginItemTooltip()) {
                ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30.f);
                ImGui::TextUnformatted(text);
                ImGui::PopTextWrapPos();
                ImGui::EndTooltip();
            }
        }

        bool LoadPlacement(RECT& rect) {
            auto& settings = Settings::Get();
            rect.left = (LONG)settings.GetNumber("panel_left", -1e9f);
            rect.top = (LONG)settings.GetNumber("panel_top", -1e9f);
            rect.right = (LONG)settings.GetNumber("panel_right", -1e9f);
            rect.bottom = (LONG)settings.GetNumber("panel_bottom", -1e9f);
            return rect.right - rect.left >= 200 && rect.bottom - rect.top >= 200 &&
                   MonitorFromRect(&rect, MONITOR_DEFAULTTONULL);
        }

    } // namespace

    SettingsPanel::~SettingsPanel() {
        Stop();
    }

    void SettingsPanel::Start(Host host) {
        if (m_thread.joinable()) {
            return;
        }
        m_host = std::move(host);
        m_visible = false;
        m_placed = false;
        m_thread = std::thread([this] { ThreadMain(); });
    }

    void SettingsPanel::Stop() {
        if (!m_thread.joinable()) {
            return;
        }
        // The window may not exist yet; keep asking until the thread is gone.
        while (true) {
            const HWND hwnd = m_hwnd;
            if (hwnd) {
                PostMessage(hwnd, WM_PANEL_QUIT, 0, 0);
            }
            if (WaitForSingleObject(m_thread.native_handle(), 50) == WAIT_OBJECT_0) {
                break;
            }
        }
        m_thread.join();
        m_thread = {};
    }

    void SettingsPanel::Toggle() {
        const HWND hwnd = m_hwnd;
        if (hwnd) {
            PostMessage(hwnd, WM_PANEL_TOGGLE, 0, 0);
        }
    }

    void SettingsPanel::SetViewerWindow(HWND hwnd) {
        m_viewer = hwnd;
        OnViewerChanged();
    }

    void SettingsPanel::OnViewerChanged() {
        const HWND hwnd = m_hwnd;
        if (hwnd) {
            PostMessage(hwnd, WM_PANEL_VIEWER, 0, 0);
        }
    }

    void SettingsPanel::ThreadMain() {
        SetThreadDescription(GetCurrentThread(), L"PhantomHMD Settings Panel");
        UiMode::MarkOwnThread();
        SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

        WNDCLASSEXW wndClassEx = {sizeof(wndClassEx)};
        wndClassEx.lpfnWndProc = WndProc;
        wndClassEx.style = CS_HREDRAW | CS_VREDRAW;
        wndClassEx.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wndClassEx.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
        wndClassEx.lpszClassName = k_className;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCWSTR)&WndProc,
                           &wndClassEx.hInstance);
        // May fail if a previous session registered it already.
        RegisterClassExW(&wndClassEx);

        HWND hwnd = CreateWindowExW(k_exStyle,
                                    k_className,
                                    L"PhantomHMD settings",
                                    k_style,
                                    CW_USEDEFAULT,
                                    CW_USEDEFAULT,
                                    k_defaultWidth,
                                    k_defaultHeight,
                                    nullptr,
                                    nullptr,
                                    wndClassEx.hInstance,
                                    this);
        if (!hwnd) {
            ErrorLog("Settings panel: CreateWindowExW() failed\n");
            return;
        }

        bool ok = CreateDevice();
        if (ok) {
            IMGUI_CHECKVERSION();
            ImGui::CreateContext();
            ImGuiIO& io = ImGui::GetIO();
            // No imgui.ini next to the game.
            io.IniFilename = nullptr;
            io.LogFilename = nullptr;
            wchar_t fontsFolder[MAX_PATH]{};
            GetWindowsDirectoryW(fontsFolder, MAX_PATH);
            const std::filesystem::path font = std::filesystem::path(fontsFolder) / L"Fonts" / L"segoeui.ttf";
            std::error_code error;
            if (std::filesystem::exists(font, error)) {
                io.Fonts->AddFontFromFileTTF(font.string().c_str(), 16.f);
            }
            ok = ImGui_ImplWin32_Init(hwnd) && ImGui_ImplDX11_Init(m_device.Get(), m_context.Get());
            ApplyDpi(ImGui_ImplWin32_GetDpiScaleForHwnd(hwnd));
        }
        if (!ok) {
            ErrorLog("Settings panel: failed to initialize D3D11 or Dear ImGui\n");
        } else {
            Log("Settings panel ready: %s, or the viewer's window menu, opens it\n",
                DescribeHotkey(Hotkey::Panel).c_str());
        }

        m_hwnd = hwnd;
        m_docked = Settings::Get().GetNumber("panel_docked", 0.f) != 0.f;
        m_collapsed = Settings::Get().GetNumber("panel_collapsed", 0.f) != 0.f;
        // Open if it was open when the last session ended.
        if (ok && Settings::Get().GetNumber("panel_open", 1.f) != 0.f) {
            SetVisible(true);
        }
        MSG msg{};
        bool quit = false;
        while (!quit) {
            // Docked, it is hidden while the viewer is (minimized, or not open yet).
            const bool shown = m_visible && IsWindowVisible(hwnd);
            MsgWaitForMultipleObjects(0, nullptr, FALSE, shown ? k_framePeriodMs : INFINITE, QS_ALLINPUT);
            while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) {
                    quit = true;
                    break;
                }
                TranslateMessage(&msg);
                DispatchMessage(&msg);
            }
            if (!quit && ok && m_visible && IsWindowVisible(hwnd)) {
                Render();
            }
            if (!quit && m_placementDue) {
                m_placementDue = false;
                UpdatePlacement();
            }
            if (m_saveDue && Now() >= m_saveDue) {
                m_saveDue = 0;
                Settings::Get().Save();
            }
        }
        m_hwnd = nullptr;

        if (ok) {
            ImGui_ImplDX11_Shutdown();
            ImGui_ImplWin32_Shutdown();
        }
        if (ImGui::GetCurrentContext()) {
            ImGui::DestroyContext();
        }
        m_rtv.Reset();
        m_swapchain.Reset();
        m_context.Reset();
        m_device.Reset();
        Settings::Get().Save();
    }

    bool SettingsPanel::CreateDevice() {
        UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0};
        if (FAILED(D3D11CreateDevice(nullptr,
                                     D3D_DRIVER_TYPE_HARDWARE,
                                     nullptr,
                                     flags,
                                     levels,
                                     (UINT)std::size(levels),
                                     D3D11_SDK_VERSION,
                                     m_device.ReleaseAndGetAddressOf(),
                                     nullptr,
                                     m_context.ReleaseAndGetAddressOf()))) {
            return false;
        }
        return true;
    }

    void SettingsPanel::ApplyDpi(float scale) {
        m_dpiScale = scale > 0 ? scale : 1.f;
        ImGuiStyle style;
        ImGui::StyleColorsDark(&style);
        style.WindowRounding = 0.f;
        style.FrameRounding = 3.f;
        style.ScaleAllSizes(m_dpiScale);
        style.FontScaleDpi = m_dpiScale;
        ImGui::GetStyle() = style;
    }

    void SettingsPanel::SetVisible(bool visible) {
        const HWND hwnd = m_hwnd;
        if (!hwnd || visible == m_visible) {
            return;
        }
        if (visible) {
            // Re-read the presets and the selection each time the panel opens.
            m_presets = ListPresets();
            m_selectedPreset = Settings::Get().GetString("preset", GetDefaultPresetName());
            m_gazeEnabled = Settings::Get().GetNumber("gaze_enabled", 1.f) != 0.f;
        } else if (m_capturingHotkey >= 0) {
            m_capturingHotkey = -1;
            if (m_host.head) {
                m_host.head->CancelKeyCapture();
            }
        }
        m_visible = visible;
        UpdatePlacement();
        // Remembered for the next session.
        Settings::Get().SetNumber("panel_open", visible ? 1.f : 0.f);
        MarkChanged();
    }

    void SettingsPanel::UpdatePlacement() {
        const HWND hwnd = m_hwnd;
        if (!hwnd) {
            return;
        }
        UINT flags = SWP_NOACTIVATE;
        const DWORD style = (DWORD)GetWindowLongPtrW(hwnd, GWL_STYLE);
        const DWORD wanted = m_docked ? k_dockedStyle : k_style;
        if ((style & k_styleMask) != wanted) {
            SetWindowLongPtrW(hwnd, GWL_STYLE, (style & ~k_styleMask) | wanted);
            flags |= SWP_FRAMECHANGED;
            // Undocked: back to its own placement.
            m_placed = false;
        }

        bool show = m_visible;
        bool move = false;
        RECT rect{};
        if (m_docked) {
            show = show && GetDockedRect(rect);
            move = true;
        } else if (show && !m_placed) {
            m_placed = true;
            move = true;
            if (!LoadPlacement(rect)) {
                // Top left of the work area of the monitor with the cursor (the viewer, usually).
                POINT cursor{};
                GetCursorPos(&cursor);
                MONITORINFO monitorInfo{sizeof(monitorInfo)};
                GetMonitorInfo(MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY), &monitorInfo);
                const float scale = ImGui_ImplWin32_GetDpiScaleForMonitor(
                    MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY));
                const LONG width = (LONG)(k_defaultWidth * scale);
                // 16 px margin above and below.
                const LONG height = std::min((LONG)(k_defaultHeight * scale),
                                             monitorInfo.rcWork.bottom - monitorInfo.rcWork.top - 32);
                rect = {monitorInfo.rcWork.left + 16,
                        monitorInfo.rcWork.top + 16,
                        monitorInfo.rcWork.left + 16 + width,
                        monitorInfo.rcWork.top + 16 + height};
                // A couple of frames lets ImGui settle the layout first.
                m_fitFrames = 2;
            }
        }

        if (!show) {
            if (IsWindowVisible(hwnd)) {
                ShowWindow(hwnd, SW_HIDE);
            }
            if (flags & SWP_FRAMECHANGED) {
                SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, flags | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER);
            }
            return;
        }
        // To the top of the always-on-top windows: above the viewer, which a maximize brings to the top.
        if (!move) {
            flags |= SWP_NOMOVE | SWP_NOSIZE;
        }
        SetWindowPos(hwnd, HWND_TOPMOST, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top, flags);
        if (!IsWindowVisible(hwnd)) {
            ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        }
    }

    // Over the right edge of the viewer's client area (physical pixels: both windows are per-monitor DPI aware).
    bool SettingsPanel::GetDockedRect(RECT& rect) const {
        const HWND viewer = m_viewer;
        RECT client{};
        POINT origin{};
        if (!viewer || !IsWindowVisible(viewer) || IsIconic(viewer) || !GetClientRect(viewer, &client) ||
            client.right < 1 || client.bottom < 1 || !ClientToScreen(viewer, &origin)) {
            return false;
        }
        const float scale = std::max(1u, GetDpiForWindow(viewer)) / 96.f;
        const LONG width = std::min(client.right, (LONG)((m_collapsed ? k_tabWidth : k_dockedWidth) * scale));
        const LONG height = m_collapsed ? std::min(client.bottom, (LONG)(k_tabHeight * scale)) : client.bottom;
        rect = {origin.x + client.right - width, origin.y, origin.x + client.right, origin.y + height};
        return true;
    }

    void SettingsPanel::SetDocked(bool docked) {
        if (docked == m_docked) {
            return;
        }
        m_docked = docked;
        m_collapsed = false;
        Settings::Get().SetNumber("panel_docked", docked ? 1.f : 0.f);
        Settings::Get().SetNumber("panel_collapsed", 0.f);
        MarkChanged();
        m_placementDue = true;
        Log("Settings panel %s\n", docked ? "docked in the viewer" : "floating");
    }

    void SettingsPanel::SetCollapsed(bool collapsed) {
        if (collapsed == m_collapsed) {
            return;
        }
        m_collapsed = collapsed;
        Settings::Get().SetNumber("panel_collapsed", collapsed ? 1.f : 0.f);
        MarkChanged();
        m_placementDue = true;
    }

    void SettingsPanel::SavePlacement() {
        const HWND hwnd = m_hwnd;
        RECT rect{};
        if (!hwnd || m_docked || !GetWindowRect(hwnd, &rect)) {
            return;
        }
        auto& settings = Settings::Get();
        settings.SetNumber("panel_left", (float)rect.left);
        settings.SetNumber("panel_top", (float)rect.top);
        settings.SetNumber("panel_right", (float)rect.right);
        settings.SetNumber("panel_bottom", (float)rect.bottom);
        MarkChanged();
    }

    void SettingsPanel::FitHeightToContents(float contentHeight) {
        const HWND hwnd = m_hwnd;
        RECT window{}, client{};
        if (!hwnd || !GetWindowRect(hwnd, &window) || !GetClientRect(hwnd, &client)) {
            return;
        }
        MONITORINFO monitorInfo{sizeof(monitorInfo)};
        GetMonitorInfo(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitorInfo);
        // Title bar and borders, plus the 16 px margin at the bottom of the work area.
        const LONG frame = (window.bottom - window.top) - client.bottom;
        const LONG height = std::min((LONG)std::ceil(contentHeight) + frame, monitorInfo.rcWork.bottom - 16 - window.top);
        if (height > 200 && height != window.bottom - window.top) {
            // Not saved: until the user moves or resizes it, each new session fits the panel again.
            SetWindowPos(hwnd, nullptr, 0, 0, window.right - window.left, height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }

    void SettingsPanel::MarkChanged() {
        m_saveDue = Now() + SecondsToQpc(k_saveDelaySeconds);
    }

    void SettingsPanel::Render() {
        if (!m_swapchain || m_resizePending) {
            m_resizePending = false;
            RECT client{};
            GetClientRect(m_hwnd, &client);
            const UINT width = std::max(1L, client.right);
            const UINT height = std::max(1L, client.bottom);
            m_rtv.Reset();
            if (!m_swapchain) {
                ComPtr<IDXGIDevice> dxgiDevice;
                ComPtr<IDXGIAdapter> adapter;
                ComPtr<IDXGIFactory2> factory;
                if (FAILED(m_device.As(&dxgiDevice)) || FAILED(dxgiDevice->GetAdapter(&adapter)) ||
                    FAILED(adapter->GetParent(IID_PPV_ARGS(factory.ReleaseAndGetAddressOf())))) {
                    return;
                }
                DXGI_SWAP_CHAIN_DESC1 desc{};
                desc.Width = width;
                desc.Height = height;
                desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
                desc.SampleDesc.Count = 1;
                desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
                desc.BufferCount = 2;
                desc.Scaling = DXGI_SCALING_STRETCH;
                desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
                desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
                if (FAILED(factory->CreateSwapChainForHwnd(
                        m_device.Get(), m_hwnd, &desc, nullptr, nullptr, m_swapchain.ReleaseAndGetAddressOf()))) {
                    return;
                }
                factory->MakeWindowAssociation(m_hwnd, DXGI_MWA_NO_WINDOW_CHANGES);
            } else if (FAILED(m_swapchain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0))) {
                return;
            }
            ComPtr<ID3D11Texture2D> backBuffer;
            if (FAILED(m_swapchain->GetBuffer(0, IID_PPV_ARGS(backBuffer.ReleaseAndGetAddressOf()))) ||
                FAILED(m_device->CreateRenderTargetView(backBuffer.Get(), nullptr, m_rtv.ReleaseAndGetAddressOf()))) {
                return;
            }
            m_width = width;
            m_height = height;
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        DrawContents();
        ImGui::Render();

        const float clear[4] = {0.06f, 0.06f, 0.07f, 1.f};
        m_context->OMSetRenderTargets(1, m_rtv.GetAddressOf(), nullptr);
        m_context->ClearRenderTargetView(m_rtv.Get(), clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        m_swapchain->Present(1, 0);
    }

    void SettingsPanel::DrawContents() {
        const ImGuiViewport* viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->WorkPos);
        ImGui::SetNextWindowSize(viewport->WorkSize);
        // A scroll bar when the contents don't fit (a docked panel is as tall as the viewer).
        const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                       ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoMove |
                                       ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus;

        if (m_docked && m_collapsed) {
            // The tab: one button that expands the panel.
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(2.f * m_dpiScale, 2.f * m_dpiScale));
            ImGui::Begin("Settings", nullptr, flags | ImGuiWindowFlags_NoScrollbar);
            ImGui::PopStyleVar();
            if (ImGui::Button("<##expand", ImGui::GetContentRegionAvail())) {
                SetCollapsed(false);
            }
            ImGui::SetItemTooltip("PhantomHMD settings");
            ImGui::End();
            return;
        }

        ImGui::Begin("Settings", nullptr, flags);

        ImGui::TextUnformatted(m_host.applicationName.c_str());
        if (m_host.describeSession) {
            ImGui::SameLine();
            ImGui::TextDisabled("%s", m_host.describeSession().c_str());
        }
        bool docked = m_docked;
        if (ImGui::Checkbox("Dock in the viewer", &docked)) {
            SetDocked(docked);
        }
        HelpMarker("Shows the panel inside the viewer, along its right edge, instead of in its own window: it moves, "
                   "resizes and minimizes with the viewer, and stays visible when the viewer is maximized. It collapses "
                   "to a small tab in the viewer's top right corner.");
        if (m_docked) {
            ImGui::SameLine();
            if (ImGui::SmallButton("Collapse >")) {
                SetCollapsed(true);
            }
        }
        ImGui::Spacing();

        if (ImGui::CollapsingHeader("Headset", ImGuiTreeNodeFlags_DefaultOpen)) {
            DrawHeadset();
        }
        if (ImGui::CollapsingHeader("Eye tracking", ImGuiTreeNodeFlags_DefaultOpen)) {
            DrawGaze();
        }
        if (ImGui::CollapsingHeader("Head", ImGuiTreeNodeFlags_DefaultOpen)) {
            DrawHead();
        }
        if (ImGui::CollapsingHeader("Viewer", ImGuiTreeNodeFlags_DefaultOpen)) {
            DrawViewer();
        }
        if (ImGui::CollapsingHeader("Inspection (viewer only)", ImGuiTreeNodeFlags_DefaultOpen)) {
            DrawInspection();
        }
        if (ImGui::CollapsingHeader("Performance and capture", ImGuiTreeNodeFlags_DefaultOpen)) {
            DrawPerformance();
        }
        if (ImGui::CollapsingHeader("Hotkeys")) {
            DrawHotkeys();
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::TextDisabled("%s", Settings::Get().GetFilePath().string().c_str());
        if (ImGui::SmallButton("Open settings folder")) {
            ShellExecuteW(nullptr, L"open", Settings::Get().GetFolder().c_str(), nullptr, nullptr, SW_SHOWNOACTIVATE);
        }

        if (m_fitFrames > 0 && --m_fitFrames == 0 && !m_docked) {
            FitHeightToContents(ImGui::GetCursorPosY() + ImGui::GetStyle().WindowPadding.y);
        }

        ImGui::End();
    }

    void SettingsPanel::DrawHeadset() {
        const HeadsetPreset& active = m_host.activePreset;
        ImGui::Text("Running: %s", active.name.c_str());
        HelpMarker("The preset the app's VR session started with. A new preset applies the next time the app starts "
                   "VR (in practice: restart the app).");

        const HeadsetPreset* selected = nullptr;
        for (const auto& preset : m_presets) {
            if (preset.name == m_selectedPreset) {
                selected = &preset;
            }
        }
        if (!selected && !m_presets.empty()) {
            selected = &m_presets.front();
        }

        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::BeginCombo("##preset", selected ? selected->name.c_str() : "")) {
            for (const auto& preset : m_presets) {
                const bool isSelected = selected && preset.name == selected->name;
                std::string label = preset.name;
                if (!preset.file.empty()) {
                    label += "  (" + preset.file.filename().string() + ")";
                }
                if (ImGui::Selectable(label.c_str(), isSelected)) {
                    m_selectedPreset = preset.name;
                    Settings::Get().SetString("preset", preset.name);
                    MarkChanged();
                    Log("Headset preset selected: %s (applies at the next VR start)\n", preset.name.c_str());
                }
                if (isSelected) {
                    ImGui::SetItemDefaultFocus();
                }
            }
            ImGui::EndCombo();
        }
        for (const auto& preset : m_presets) {
            if (preset.name == m_selectedPreset) {
                selected = &preset;
            }
        }

        if (selected) {
            if (selected->name != active.name) {
                ImGui::TextColored(ImVec4(1.f, 0.8f, 0.2f, 1.f), "Applies the next time the app starts VR.");
            }
            if (!selected->description.empty()) {
                ImGui::TextWrapped("%s", selected->description.c_str());
            }

            const auto sizes = ComputeViewSizes(*selected);
            if (ImGui::BeginTable("preset", 2, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg)) {
                auto row = [](const char* name, const std::string& value) {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::TextDisabled("%s", name);
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(value.c_str());
                };
                const float* l = selected->fovDegrees[0];
                const float* r = selected->fovDegrees[1];
                row("System name", selected->systemName);
                if (selected->vendorId) {
                    row("Vendor ID", fmt::format("0x{:04X}", selected->vendorId));
                }
                row("Refresh rate", fmt::format("{:.0f} Hz", selected->refreshRate));
                row("Stereo, per eye", fmt::format("{} x {}", sizes.stereo[0], sizes.stereo[1]));
                row("FOV left eye",
                    fmt::format("L {:.1f}  R {:.1f}  U {:.1f}  D {:.1f}", l[0], l[1], l[2], l[3]));
                row("FOV right eye",
                    fmt::format("L {:.1f}  R {:.1f}  U {:.1f}  D {:.1f}", r[0], r[1], r[2], r[3]));
                row("Combined FOV",
                    fmt::format("{:.0f} x {:.0f} deg",
                                // Canting turns the left eye's view left and the right eye's right.
                                (r[1] + selected->cantDegrees) - (l[0] - selected->cantDegrees),
                                std::max(l[2], r[2]) - std::min(l[3], r[3])));
                row("IPD", fmt::format("{:.1f} mm", selected->ipdMillimeters));
                if (selected->cantDegrees != 0) {
                    row("Cant", fmt::format("{:.1f} deg outward per eye", selected->cantDegrees));
                }
                row("Quad: outer",
                    fmt::format("{} x {} ({:.2f}x density)", sizes.outer[0], sizes.outer[1], selected->outerDensity));
                row("Quad: inner",
                    fmt::format("{} x {} ({:.0f}% of the FOV)",
                                sizes.inner[0],
                                sizes.inner[1],
                                selected->innerFovFraction * 100.f));
                row("Quad: foveated",
                    fmt::format("{} x {} ({:.0f}% of the FOV)",
                                sizes.innerFoveated[0],
                                sizes.innerFoveated[1],
                                selected->innerFovFractionFoveated * 100.f));
                ImGui::EndTable();
            }
        }

        if (ImGui::Button("Reload presets")) {
            m_presets = ListPresets();
        }
        ImGui::SameLine();
        if (ImGui::Button("Open presets folder")) {
            ShellExecuteW(nullptr, L"open", GetPresetsFolder().c_str(), nullptr, nullptr, SW_SHOWNOACTIVATE);
        }
        HelpMarker("User presets are .json files in this folder (see example.json). A user preset with a built-in "
                   "preset's name replaces it.");
    }

    void SettingsPanel::DrawGaze() {
        if (ImGui::Checkbox("Emulated eye tracker", &m_gazeEnabled)) {
            Settings::Get().SetNumber("gaze_enabled", m_gazeEnabled ? 1.f : 0.f);
            MarkChanged();
        }
        HelpMarker("Whether the headset reports an eye tracker (XR_EXT_eye_gaze_interaction, foveated rendering's "
                   "gaze). Applies the next time the app starts VR.");

        EmulatedGaze* gaze = m_host.gaze;
        if (!gaze || !gaze->IsRunning()) {
            ImGui::TextDisabled("No emulated eye tracker in this session.");
            return;
        }

        GazeConfig config = gaze->GetConfig();
        bool changed = false;
        bool liveChanged = false;

        static const char* const sources[] = {
            "Cursor over the viewer", "Random saccades", "Saccade pattern", "Script"};
        int source = (int)config.source;
        if (ImGui::Combo("Source", &source, sources, (int)std::size(sources))) {
            config.source = (uint32_t)source;
            changed = true;
        }
        if (config.source == 0) {
            static const char* const outside[] = {"Hold the last gaze", "Centre", "Gaze lost"};
            int value = (int)config.outside;
            if (ImGui::Combo("Cursor outside", &value, outside, (int)std::size(outside))) {
                config.outside = (uint32_t)value;
                changed = true;
            }
            HelpMarker("What the gaze does when the cursor leaves the viewer's eye panes.");
        } else if (config.source == 3) {
            if (ImGui::BeginCombo("Script", config.script.c_str())) {
                // Listed when the combo opens, so new files show up.
                for (const auto& name : ListGazeScripts()) {
                    if (ImGui::Selectable(name.c_str(), name == config.script)) {
                        config.script = name;
                        changed = true;
                    }
                }
                ImGui::EndCombo();
            }
            HelpMarker("Gaze scripts are .json files in the scripts folder (see example.json): points with x and y in "
                       "degrees, fixation_ms, and optionally saccade_ms and lost. The script replays the same way every "
                       "time it restarts: when the session starts, when it is picked, and with Restart.");
            if (ImGui::Button("Restart")) {
                gaze->OnCommand(GazeCommand::Restart);
            }
            ImGui::SameLine();
            if (ImGui::Button("Open scripts folder")) {
                ShellExecuteW(nullptr, L"open", GetGazeScriptsFolder().c_str(), nullptr, nullptr, SW_SHOWNOACTIVATE);
            }
            const GazeScriptStatus script = gaze->GetScriptStatus();
            if (!script.loaded) {
                ImGui::TextColored(ImVec4(1.f, 0.5f, 0.3f, 1.f), "%s", script.error.c_str());
            } else if (script.finished) {
                ImGui::TextDisabled("%u points, finished (%.1f s)", script.points, script.seconds);
            } else {
                ImGui::TextDisabled("Point %u of %u, pass %u%s, %.1f s (%.1f s per pass)",
                                    script.point + 1,
                                    script.points,
                                    script.pass + 1,
                                    script.loop ? "" : " (no loop)",
                                    script.seconds,
                                    script.passSeconds);
            }
        } else {
            changed |= ImGui::SliderFloat("Saccade range", &config.saccadeRangeDegrees, 1.f, 60.f, "+/- %.0f deg");
            changed |= ImGui::SliderFloat("Fixation", &config.fixationMs, 50.f, 3000.f, "%.0f ms");
            HelpMarker("Mean time between saccades (random saccades vary it from 0.5x to 1.5x).");
        }

        int rate = (int)config.rate;
        if (ImGui::SliderInt("Tracker rate", &rate, 30, 1000, "%d Hz")) {
            config.rate = (uint32_t)rate;
            changed = true;
        }
        changed |= ImGui::SliderFloat("Latency", &config.latencyMs, 0.f, 500.f, "%.0f ms");
        changed |= ImGui::SliderFloat("Noise", &config.noiseDegrees, 0.f, 8.f, "%.1f deg");
        HelpMarker("Standard deviation, per axis.");
        changed |= ImGui::SliderFloat("Dropouts", &config.dropoutRatePerMinute, 0.f, 120.f, "%.0f / min");
        changed |= ImGui::SliderFloat("Dropout length", &config.dropoutDurationMs, 10.f, 2000.f, "%.0f ms");
        int seed = (int)std::min(config.seed, 1000u);
        if (ImGui::SliderInt("Random seed", &seed, 0, 1000, seed == 0 ? "0 (different every run)" : "%d")) {
            config.seed = (uint32_t)seed;
            changed = true;
        }
        HelpMarker("With a seed, the noise, the dropouts and the random saccades repeat the same way each time the "
                   "source restarts (session start, K). Changing it restarts the source.");

        liveChanged |= ImGui::Checkbox("Hold", &config.hold);
        ImGui::SameLine();
        liveChanged |= ImGui::Checkbox("Gaze lost", &config.manualLoss);
        ImGui::SameLine();
        liveChanged |= ImGui::Checkbox("Lock to centre", &config.centreLock);
        HelpMarker("Hold keeps the gaze where it was, with no saccades, latency, noise or dropouts (the magnifier also "
                   "holds it while it is on). Not saved: they are off when a session starts.");

        XrVector2f angles{};
        double age = 0;
        if (gaze->GetGaze(angles, &age)) {
            constexpr float toDegrees = 180.f / 3.14159265358979f;
            ImGui::TextDisabled(
                "Gaze %+.1f, %+.1f deg (sample %.0f ms old)", angles.x * toDegrees, angles.y * toDegrees, age * 1000);
        } else {
            ImGui::TextDisabled("Gaze: not valid");
        }

        if (changed || liveChanged) {
            gaze->SetConfig(config);
        }
        if (changed) {
            config.Store();
            MarkChanged();
        }
    }

    void SettingsPanel::DrawHead() {
        HeadInput* head = m_host.head;
        if (!head || !head->IsRunning()) {
            ImGui::TextDisabled("No head input in this session.");
            return;
        }
        HeadConfig config = head->GetConfig();
        bool changed = false;
        float sensitivity = config.sensitivity / 1000.f;
        if (ImGui::SliderFloat("Look sensitivity", &sensitivity, 0.01f, 1.f, "%.3f deg/px")) {
            config.sensitivity = sensitivity * 1000.f;
            changed = true;
        }
        changed |= ImGui::Checkbox("Invert look up/down", &config.invertY);
        changed |= ImGui::Checkbox("Left Ctrl looks too", &config.leftCtrlLooks);
        HelpMarker("Left Ctrl is a look key while the app has the focus (the app then never sees it). Off by default: "
                   "many games use Left Ctrl.");
        float speed = config.moveSpeed / 1000.f;
        if (ImGui::SliderFloat("Move speed", &speed, 0.05f, 5.f, "%.2f m/s")) {
            config.moveSpeed = speed * 1000.f;
            changed = true;
        }
        if (ImGui::Button("Recentre")) {
            head->Recentre();
        }
        bool uiMode = UiMode::Get().IsEnabled();
        if (ImGui::Checkbox("UI mode", &uiMode)) {
            UiMode::Get().SetEnabled(uiMode);
        }
        HelpMarker(fmt::format("The mouse over the viewer drives the app's menus: where the cursor points on the "
                               "UI layer, the app is told its cursor is, and clicks and the wheel go to it ({}). "
                               "On by default, and remembered.",
                               DescribeHotkey(Hotkey::UiMode))
                       .c_str());
        if (const std::string status = UiMode::Get().GetStatus(); !status.empty()) {
            ImGui::SameLine();
            ImGui::TextDisabled("%s", status.c_str());
        }

        if (changed) {
            head->SetConfig(config);
            config.Store();
            MarkChanged();
        }
    }

    void SettingsPanel::DrawViewer() {
        ViewerView& view = ViewerView::Get();
        const char* layouts[(size_t)ViewerLayout::Count];
        for (uint32_t i = 0; i < (uint32_t)ViewerLayout::Count; i++) {
            layouts[i] = DescribeViewerLayout((ViewerLayout)i);
        }
        int layout = (int)view.GetLayout();
        if (ImGui::Combo("Layout", &layout, layouts, (int)std::size(layouts))) {
            view.SetLayout((ViewerLayout)layout);
        }
        HelpMarker(fmt::format("Which eyes the viewer shows, and how ({} cycles). They are fitted in the window, with "
                               "black bars.",
                               DescribeHotkey(Hotkey::ViewerLayout))
                       .c_str());
        float zoom = view.GetZoom();
        if (ImGui::SliderFloat("Zoom##viewer", &zoom, k_viewerMinZoom, k_viewerMaxZoom, "%.2fx",
                               ImGuiSliderFlags_Logarithmic)) {
            view.SetZoom(zoom, false);
            MarkChanged();
        }
        HelpMarker(fmt::format("Each pane shows the centre of its eye's view, enlarged and filtered ({} and {}, or "
                               "the wheel while looking; {} resets). Not the magnifier: the gaze, UI mode and the "
                               "reticle follow what is shown.",
                               DescribeHotkey(Hotkey::ZoomIn),
                               DescribeHotkey(Hotkey::ZoomOut),
                               DescribeHotkey(Hotkey::ZoomReset))
                       .c_str());
        if (zoom > 1.f) {
            ImGui::SameLine();
            if (ImGui::SmallButton("Reset")) {
                view.ResetZoom();
            }
        }
    }

    void SettingsPanel::DrawInspection() {
        // The inset outline is kept with the head input (its O key predates the inspection settings).
        if (HeadInput* head = m_host.head; head && head->IsRunning()) {
            HeadConfig headConfig = head->GetConfig();
            if (ImGui::Checkbox("Inset outline", &headConfig.insetOutline)) {
                head->SetConfig(headConfig);
                headConfig.Store();
                MarkChanged();
            }
            HelpMarker(fmt::format("The outline of the quad views inner views ({}).",
                                   DescribeHotkey(Hotkey::Outline))
                           .c_str());
        }

        Inspection* inspection = m_host.inspection;
        if (!inspection) {
            return;
        }
        InspectionConfig config = inspection->GetConfig();
        bool changed = false;

        static const char* const views[] = {"Normal", "Tint", "Flicker", "Difference"};
        int view = (int)config.insetView;
        if (ImGui::Combo("Inset view", &view, views, (int)std::size(views))) {
            config.insetView = (InsetView)view;
            changed = true;
        }
        HelpMarker((DescribeHotkey(Hotkey::InsetView) +
                    ". Quad views only.\n"
                    "Tint: tints the inset.\n"
                    "Flicker: alternates between the composited image and the outer view alone, so whatever the inner "
                    "views render differently (exposure, detail, shadows, anti-aliasing) flickers.\n"
                    "Difference: |inner - outer| inside the inset, times the gain; the outer view dimmed outside it.")
                       .c_str());
        if (config.insetView == InsetView::Flicker) {
            changed |= ImGui::SliderFloat("Flicker rate", &config.flickerHz, 0.25f, 15.f, "%.2f Hz");
        } else if (config.insetView == InsetView::Difference) {
            changed |= ImGui::SliderFloat("Difference gain", &config.diffGain, 1.f, 64.f, "x%.0f");
        }

        bool magnifier = config.magnifier != 0;
        if (ImGui::Checkbox("Magnifier", &magnifier)) {
            config.magnifier = magnifier ? 4 : 0;
            changed = true;
        }
        HelpMarker((DescribeHotkey(Hotkey::Magnifier) +
                    " (off, 2x, 4x, 8x). A point-sampled loupe at the cursor over the viewer. In a quad views session, "
                    "the zoom is in viewer pixels per pixel of the composited image, which has the inner views' pixel "
                    "density.")
                       .c_str());
        if (config.magnifier) {
            int zoom = (int)config.magnifier;
            if (ImGui::SliderInt("Zoom", &zoom, 2, 8, "%dx")) {
                config.magnifier = (uint32_t)zoom;
                changed = true;
            }
            changed |= ImGui::Checkbox("Magnify the nearest inset edge", &config.magnifierAtEdge);
            HelpMarker("The loupe shows the point of the inset's edge nearest to the cursor (marked in cyan) instead "
                       "of the area under the cursor.");
        }

        changed |= ImGui::Checkbox("Gaze reticle", &config.reticle);
        HelpMarker((DescribeHotkey(Hotkey::Reticle) +
                    ". Where the emulated gaze is, on each eye pane, as of the frame shown.")
                       .c_str());

        if (changed) {
            inspection->SetConfig(config);
            config.Store();
            MarkChanged();
        }
    }

    void SettingsPanel::DrawPerformance() {
        if (PerfHud* hud = m_host.perfHud) {
            bool enabled = hud->IsEnabled();
            if (ImGui::Checkbox("Performance HUD", &enabled)) {
                hud->SetEnabled(enabled);
                hud->Store();
                MarkChanged();
            }
            HelpMarker((DescribeHotkey(Hotkey::PerfHud) +
                        ". Frame timings, missed frames, a frame time graph, the pixels the app renders "
                        "and the API layers, in the viewer's top left corner.\n"
                       "We can't measure the app's GPU time: \"app GPU\" is the GPU time between the xrBeginFrame and "
                       "xrEndFrame markers on its queue. Pair it with PresentMon or the game's own counters. There is no "
                        "encoder or headset compositor here, so the frame rate is higher than on a real headset.")
                           .c_str());
        }

        Capture* capture = m_host.capture;
        if (!capture) {
            return;
        }
        if (ImGui::Button("Capture now")) {
            capture->Request();
        }
        HelpMarker((DescribeHotkey(Hotkey::Capture) +
                    ". Saves the next frame to a new folder: each view at its native resolution, each eye's "
                    "composited image, the viewer image, metadata.json and frametiming.csv.")
                       .c_str());
        CaptureConfig config = capture->GetConfig();
        ImGui::SameLine();
        if (ImGui::Button("Open folder")) {
            const std::filesystem::path last = capture->GetLastFolder();
            const std::filesystem::path folder = last.empty() ? config.folder : last;
            std::error_code ignored;
            std::filesystem::create_directories(folder, ignored);
            ShellExecuteW(nullptr, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
        ImGui::TextDisabled("%s", xr::wide_to_utf8(config.folder.wstring()).c_str());
        HelpMarker("capture_folder in settings.json.");
        const std::string status = capture->GetStatus();
        if (!status.empty()) {
            ImGui::TextWrapped("%s", status.c_str());
        }
        if (ImGui::SliderFloat("Frame timing", &config.frameTimingSeconds, 1.f, 60.f, "%.0f s")) {
            capture->SetConfig(config);
            config.Store();
            MarkChanged();
        }
        HelpMarker("How many seconds of frame timings a capture's frametiming.csv holds.");
    }

    void SettingsPanel::DrawHotkeys() {
        HeadInput* head = m_host.head;
        if (!head || !head->IsRunning()) {
            ImGui::TextDisabled("No head input in this session.");
            return;
        }
        HeadConfig config = head->GetConfig();
        bool changed = false;

        // The key pressed for the hotkey being changed.
        if (m_capturingHotkey >= 0) {
            uint32_t key = 0;
            const HeadInput::KeyCapture state = head->PollKeyCapture(key);
            if (state == HeadInput::KeyCapture::Captured) {
                const Hotkey hotkey = (Hotkey)m_capturingHotkey;
                const Hotkey lost = config.hotkeys.Assign(hotkey, key);
                m_hotkeyNote.clear();
                if (lost != Hotkey::Count) {
                    m_hotkeyNote = fmt::format("{} was the key for {} ({}); that has no key now.",
                                               GetKeyName(key),
                                               GetHotkeyInfo(lost).label,
                                               IsWhileLooking(lost) ? "while looking" : "any time");
                }
                Log("Hotkeys: %s is now %s\n", GetHotkeyInfo(hotkey).setting, GetKeyName(key).c_str());
                changed = true;
            }
            if (state != HeadInput::KeyCapture::Waiting) {
                m_capturingHotkey = -1;
            }
        }

        ImGui::TextWrapped("Click a key, then press the new one (Escape cancels). Right-click a key to remove it. Keys "
                           "go by their place on the keyboard, named as on a US keyboard.");

        static const char* const buttons[] = {"None", "Mouse Back", "Mouse Forward", "Middle button"};
        static_assert(std::size(buttons) == (size_t)LookButton::Count);
        int button = (int)config.hotkeys.lookButton;
        if (ImGui::Combo("Look button (hold)", &button, buttons, (int)std::size(buttons))) {
            config.hotkeys.lookButton = (LookButton)button;
            changed = true;
        }
        HelpMarker("The mouse button that looks while held, besides the look key. The game never sees it.");

        if (ImGui::BeginTable("hotkeys", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg)) {
            ImGui::TableSetupColumn("action", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("key", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 9.f);
            for (uint32_t i = 0; i < k_hotkeyCount; i++) {
                if (i == 1 || i == k_firstWhileLooking) {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::Spacing();
                    ImGui::TextDisabled(i == 1 ? "Any time (these keys never reach the game)"
                                               : "While looking (the game gets these keys otherwise)");
                }
                const Hotkey hotkey = (Hotkey)i;
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted(GetHotkeyInfo(hotkey).label);
                ImGui::TableNextColumn();
                const uint32_t key = config.hotkeys.keys[i];
                std::string text;
                if (m_capturingHotkey == (int)i) {
                    text = "Press a key...";
                } else {
                    text = GetKeyName(key);
                    if (const std::string label = GetKeyLayoutLabel(key); !label.empty()) {
                        text += " (" + label + ")";
                    }
                }
                text += "##hotkey" + std::to_string(i);
                if (m_capturingHotkey == (int)i) {
                    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.6f, 0.4f, 0.1f, 1.f));
                }
                if (ImGui::Button(text.c_str(), ImVec2(-FLT_MIN, 0))) {
                    if (m_capturingHotkey == (int)i) {
                        head->CancelKeyCapture();
                        m_capturingHotkey = -1;
                    } else {
                        head->BeginKeyCapture();
                        m_capturingHotkey = (int)i;
                    }
                }
                if (m_capturingHotkey == (int)i) {
                    ImGui::PopStyleColor();
                }
                if (ImGui::IsItemClicked(ImGuiMouseButton_Right) && key) {
                    config.hotkeys.Assign(hotkey, 0);
                    m_hotkeyNote.clear();
                    changed = true;
                }
                ImGui::SetItemTooltip("%s", GetHotkeyInfo(hotkey).setting);
            }
            ImGui::EndTable();
        }
        if (!m_hotkeyNote.empty()) {
            ImGui::TextColored(ImVec4(1.f, 0.8f, 0.2f, 1.f), "%s", m_hotkeyNote.c_str());
        }
        if (ImGui::Button("Reset hotkeys to defaults")) {
            if (m_capturingHotkey >= 0) {
                head->CancelKeyCapture();
                m_capturingHotkey = -1;
            }
            config.hotkeys = HotkeyBindings::Defaults();
            m_hotkeyNote.clear();
            changed = true;
        }
        HelpMarker("Left Ctrl can also look while the app has the focus: \"Left Ctrl looks too\" under Head. Changes "
                   "made here and with the hotkeys are saved.");

        if (changed) {
            head->SetConfig(config);
            config.Store();
            MarkChanged();
        }
    }

    LRESULT CALLBACK SettingsPanel::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        if (msg == WM_NCCREATE) {
            const auto create = reinterpret_cast<CREATESTRUCTW*>(lParam);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)create->lpCreateParams);
        }
        auto* self = reinterpret_cast<SettingsPanel*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (self) {
            return self->HandleMessage(hwnd, msg, wParam, lParam);
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    LRESULT SettingsPanel::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        if (ImGui::GetCurrentContext() && ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam)) {
            return true;
        }

        switch (msg) {
        case WM_MOUSEACTIVATE:
            // Clicking the panel must never take focus away from the app.
            return MA_NOACTIVATE;

        case WM_SIZE:
            m_resizePending = true;
            return 0;

        case WM_EXITSIZEMOVE:
            SavePlacement();
            return 0;

        case WM_DPICHANGED: {
            if (ImGui::GetCurrentContext()) {
                ApplyDpi(HIWORD(wParam) / 96.f);
            }
            if (m_docked) {
                // Its place is the viewer's.
                m_placementDue = true;
                return 0;
            }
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
            return 1;

        case WM_PANEL_TOGGLE:
            if (m_visible && m_docked && m_collapsed) {
                SetCollapsed(false);
            } else {
                SetVisible(!m_visible);
            }
            return 0;

        case WM_PANEL_VIEWER:
            UpdatePlacement();
            return 0;

        case WM_CLOSE:
            // The close button hides the panel.
            SetVisible(false);
            return 0;

        case WM_PANEL_QUIT:
            DestroyWindow(hwnd);
            return 0;

        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        }

        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

} // namespace phantomhmd

#endif
