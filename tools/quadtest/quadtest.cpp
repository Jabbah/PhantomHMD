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

// quadtest: a small D3D12 OpenXR app for checking Varjo quad views (XR_VARJO_quad_views + XR_VARJO_foveated_rendering).
//
// Every view is ray-cast from its own pose and FOV in a pixel shader, so the same world comes out of each view
// exactly, and any misplacement of the inner views by a runtime shows up as a break in the lines:
// - a sky of latitude/longitude lines (thin every 2 degrees, bright every 10 degrees, yellow for the horizon and
//   straight ahead) over a checkerboard tinted with the view's colour (0 red, 1 green, 2 blue, 3 amber);
// - a floor 1.6 m below the start position with 1 m and 0.25 m lines;
// - a clock hand straight ahead that turns once every 4 s, so inner and outer views from different frames show up
//   as a broken hand;
// - per view, in image space: a border in the view's colour, a label (index, name, resolution, mode) and a
//   7-segment frame counter.
// It also submits a world-locked quad, a head-locked quad and a cylinder layer (if the runtime has the extension).
//
// Without quad views the app falls back to stereo, so it runs on any D3D12 runtime.
//
// Usage: quadtest.exe [--seconds N] [--stereo] [--no-foveated] [--no-layers] [--no-tint] [--debug] [--trace-inset]
//                     [--atlas] [--mismatch exposure,shift,lod,lag,shadow|all] [--ui] [--session-delay S]
// --session-delay waits S seconds before the first frame (the --ui window is already open), as a game that loads for
// a while before it shows anything in VR.
// --atlas renders each pair of views (left/right) side by side in one swapchain, with each view's imageRect a half of
// it, instead of one swapchain per view.
// --mismatch renders the inner views deliberately different from the outer ones (brighter, turned 0.2 deg, denser
// minor lines, the clock hand 100 ms behind, the floor shadow moved), to check a runtime's inspection tools.
// --ui acts like a game with a desktop UI mirrored into VR, to check a runtime's UI mode: a 960x540 window whose
// client area is the image of a 1920x1080 world-locked quad 1 m ahead (1.0 x 0.5625 m). The window prints the mouse
// messages it gets ("ui: ...", client coordinates) and, when it changes, where GetCursorPos() puts the cursor in its
// client area.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#define XR_USE_GRAPHICS_API_D3D12
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <thread>

using Microsoft::WRL::ComPtr;

#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        XrResult r_ = (x);                                                                                             \
        if (XR_FAILED(r_)) {                                                                                           \
            printf("FAILED %d: %s (line %d)\n", (int)r_, #x, __LINE__);                                                \
            exit(1);                                                                                                   \
        }                                                                                                              \
    } while (0)

#define CHECK_HR(x)                                                                                                    \
    do {                                                                                                               \
        HRESULT hr_ = (x);                                                                                             \
        if (FAILED(hr_)) {                                                                                             \
            printf("FAILED 0x%08lx: %s (line %d)\n", (unsigned long)hr_, #x, __LINE__);                               \
            exit(1);                                                                                                   \
        }                                                                                                              \
    } while (0)

namespace {

    constexpr float kRadToDeg = 57.29577951f;
    constexpr int kMaxViews = 4;
    constexpr int kFramesInFlight = 2;
    constexpr int kLabelWidth = 1024;
    constexpr int kLabelHeight = 128;

    const char* const kViewNames[kMaxViews] = {"OUTER LEFT", "OUTER RIGHT", "INNER LEFT", "INNER RIGHT"};
    const char* const kStereoNames[2] = {"LEFT", "RIGHT"};
    const float kTints[kMaxViews][3] = {{1.0f, 0.45f, 0.45f}, {0.45f, 1.0f, 0.45f}, {0.5f, 0.65f, 1.0f}, {1.0f, 0.8f, 0.3f}};

    const char kShader[] = R"(
cbuffer Constants : register(b0) {
    float4 row0;  // view-to-world rotation, row 0; w = eye position x
    float4 row1;  // row 1; w = eye position y
    float4 row2;  // row 2; w = eye position z
    float4 tans;  // tan of FOV left, right, up, down
    float4 tint;  // view colour; w = 1 to tint the checkerboard
    float4 misc;  // time (s), frame number, view index, mismatches (bit mask, --mismatch; inner views only)
    float4 size;  // image width, height, x and y of the image in the swapchain (--atlas)
};
Texture2DArray<float> labels : register(t0);
SamplerState linearClamp : register(s0);

struct V2P { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

V2P vsmain(uint id : SV_VertexID) {
    V2P o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}

// Coverage of lines spaced `spacing` apart in v, `halfWidth` wide, anti-aliased over the pixel footprint `fw`.
// A line thinner than a pixel is drawn one pixel wide and dimmed to its coverage, so the amount of line in an area
// doesn't depend on the resolution (outer and inner views then match once filtered to the same resolution).
float lines(float v, float spacing, float halfWidth, float fw) {
    float d = abs(frac(v / spacing + 0.5) - 0.5) * spacing;
    float hw = max(halfWidth, 0.5 * fw);
    float coverage = saturate(halfWidth / max(hw, 1e-6));
    // Fade lines out where they get closer together than a few pixels, instead of letting them alias.
    float fade = saturate(2 - 8 * fw / spacing);
    return (1 - smoothstep(hw - 0.5 * fw, hw + 0.5 * fw, d)) * coverage * fade;
}

float segmentDistance(float2 p, float2 a, float2 b) {
    float2 pa = p - a, ba = b - a;
    float h = saturate(dot(pa, ba) / dot(ba, ba));
    return length(pa - ba * h);
}

static const uint kSegments[10] = {0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F};

// Distance from p (cell space: x 0..1, y 0..2, y down) to a 7-segment digit.
float digitDistance(float2 p, uint digit) {
    uint m = kSegments[digit];
    float r = 1e9;
    if (m & 1)  r = min(r, segmentDistance(p, float2(0.15, 0.1), float2(0.85, 0.1)));
    if (m & 2)  r = min(r, segmentDistance(p, float2(0.85, 0.1), float2(0.85, 1.0)));
    if (m & 4)  r = min(r, segmentDistance(p, float2(0.85, 1.0), float2(0.85, 1.9)));
    if (m & 8)  r = min(r, segmentDistance(p, float2(0.15, 1.9), float2(0.85, 1.9)));
    if (m & 16) r = min(r, segmentDistance(p, float2(0.15, 1.0), float2(0.15, 1.9)));
    if (m & 32) r = min(r, segmentDistance(p, float2(0.15, 0.1), float2(0.15, 1.0)));
    if (m & 64) r = min(r, segmentDistance(p, float2(0.15, 1.0), float2(0.85, 1.0)));
    return r;
}

// Deliberate inner/outer mismatches (--mismatch), for checking a runtime's inspection tools.
static const uint kMismatchExposure = 1, kMismatchShift = 2, kMismatchLod = 4, kMismatchLag = 8, kMismatchShadow = 16;
bool mismatch(uint kind) {
    return ((uint)misc.w & kind) != 0;
}

float3 sky(float3 dir) {
    float yaw = degrees(atan2(dir.x, -dir.z));
    float pitch = degrees(asin(clamp(dir.y, -1, 1)));
    // Pixel footprint in degrees; yaw wraps at +-180 behind the viewer.
    float2 dyaw = float2(ddx(yaw), ddy(yaw));
    dyaw -= 360 * round(dyaw / 360);
    float fwYaw = abs(dyaw.x) + abs(dyaw.y);
    float fwPitch = fwidth(pitch);

    float checker = fmod(floor(yaw / 10) + floor(pitch / 10) + 1000, 2);
    float3 base = lerp(0.10, 0.16, checker) * (tint.w > 0 ? tint.rgb : 1);

    // Yaw lines get narrower in angle towards the poles, so scale their width to keep it constant on the sphere.
    float yawScale = max(cos(radians(pitch)), 0.05);
    // LOD mismatch: the minor lines are twice as dense.
    float minorSpacing = mismatch(kMismatchLod) ? 1 : 2;
    float minor = max(lines(yaw, minorSpacing, 0.04 / yawScale, fwYaw), lines(pitch, minorSpacing, 0.04, fwPitch));
    float major = max(lines(yaw, 10, 0.08 / yawScale, fwYaw), lines(pitch, 10, 0.08, fwPitch));
    float accent = max(lines(yaw, 360, 0.12 / yawScale, fwYaw) * step(abs(pitch), 80),
                       lines(pitch, 360, 0.12, fwPitch));
    float3 c = base;
    c = lerp(c, 0.35, minor);
    c = lerp(c, 0.85, major);
    c = lerp(c, float3(1.0, 0.85, 0.1), accent);
    return c;
}

float3 floorColor(float3 hit, float distance, float3 skyColor) {
    float2 xz = hit.xz;
    float2 fw = fwidth(xz);
    float checker = fmod(floor(xz.x) + floor(xz.y) + 1000, 2);
    float3 base = lerp(0.12, 0.2, checker) * (tint.w > 0 ? tint.rgb : 1);
    float minor = max(lines(xz.x, 0.25, 0.006, fw.x), lines(xz.y, 0.25, 0.006, fw.y));
    float major = max(lines(xz.x, 1, 0.015, fw.x), lines(xz.y, 1, 0.015, fw.y));
    float3 c = lerp(base, 0.4, minor);
    c = lerp(c, 0.9, major);
    // A soft shadow 2.5 m ahead; the shadow mismatch moves it 0.15 m to the right.
    float2 shadowCentre = float2(mismatch(kMismatchShadow) ? 0.15 : 0, -2.5);
    c *= lerp(0.35, 1, smoothstep(0.5, 0.8, length(xz - shadowCentre)));
    return lerp(c, skyColor, saturate((distance - 15) / 45));
}

float4 psmain(V2P i) : SV_Target {
    float2 px = i.pos.xy - size.zw;
    float3 dirView = normalize(float3(lerp(tans.x, tans.y, i.uv.x), lerp(tans.z, tans.w, i.uv.y), -1));
    if (mismatch(kMismatchShift)) {
        // A pose error: the view is turned 0.2 deg to the left (the scene moves right).
        const float s = sin(radians(0.2)), k = cos(radians(0.2));
        dirView = float3(k * dirView.x + s * dirView.z, dirView.y, -s * dirView.x + k * dirView.z);
    }
    float3 dir = float3(dot(row0.xyz, dirView), dot(row1.xyz, dirView), dot(row2.xyz, dirView));
    float3 eye = float3(row0.w, row1.w, row2.w);

    float3 c = sky(dir);
    const float floorY = -1.6;
    if (dir.y < -1e-4) {
        float t = (floorY - eye.y) / dir.y;
        if (t > 0) {
            c = floorColor(eye + t * dir, t, c);
        }
    }

    // Clock hand straight ahead (at infinity, in the tangent plane of -Z): one turn every 4 s.
    if (dir.z < -0.1) {
        float2 q = dir.xy / -dir.z;
        float fw = fwidth(q.x) + fwidth(q.y);
        // Lag mismatch: the hand is 100 ms behind, as if from an older frame.
        float a = (misc.x - (mismatch(kMismatchLag) ? 0.1 : 0)) * 6.2831853 / 4;
        float2 tip = 0.3 * float2(sin(a), cos(a));
        float d = min(segmentDistance(q, 0, tip) - 0.006, length(q) - 0.015);
        c = lerp(c, float3(1.0, 0.45, 0.05), 1 - smoothstep(-0.5 * fw, 0.5 * fw, d));
    }

    // Exposure mismatch: the scene is 12% brighter.
    if (mismatch(kMismatchExposure)) {
        c = saturate(c * 1.12);
    }

    // Image-space overlays (sized from the image height, so they are smaller in angle on denser views).
    float h = size.y;
    float border = max(3, h * 0.003);
    if (px.x < border || px.y < border || px.x > size.x - border || px.y > size.y - border) {
        return float4(tint.rgb, 1);
    }
    float labelH = h * 0.05;
    float2 labelOrigin = float2(border * 4, border * 4);
    float2 luv = (px - labelOrigin) / float2(labelH * 8, labelH);
    if (all(luv >= 0) && all(luv <= 1)) {
        float a = labels.SampleLevel(linearClamp, float3(luv, misc.z), 0);
        c = lerp(c * 0.25, float3(1, 1, 1), a);
    }
    float cellH = labelH * 0.6;
    float2 cuv = (px - (labelOrigin + float2(0, labelH * 1.15))) / (cellH * 0.5);
    if (cuv.y >= 0 && cuv.y <= 2 && cuv.x >= 0 && cuv.x < 6 * 1.3) {
        uint index = (uint)(cuv.x / 1.3);
        float2 p = float2(cuv.x - index * 1.3, cuv.y);
        uint frame = (uint)misc.y;
        uint divisor = 1;
        for (uint k = index; k < 5; k++) divisor *= 10;
        uint digit = (frame / divisor) % 10;
        float fw = fwidth(p.x);
        float d = digitDistance(p, digit) - 0.09;
        c = lerp(c * 0.25, tint.rgb, 1 - smoothstep(-fw, fw, d));
    }
    return float4(c, 1);
}
)";

    struct alignas(16) ViewConstants {
        float row0[4];
        float row1[4];
        float row2[4];
        float tans[4];
        float tint[4];
        float misc[4];
        float size[4];
    };
    static_assert(sizeof(ViewConstants) == 7 * 16, "root constants layout");

    struct Swapchain {
        XrSwapchain handle{XR_NULL_HANDLE};
        int32_t width{}, height{};
        std::vector<XrSwapchainImageD3D12KHR> images;
        std::vector<D3D12_CPU_DESCRIPTOR_HANDLE> rtvs;
    };

    struct Options {
        double seconds{0};
        bool forceStereo{false};
        bool noFoveated{false};
        bool noLayers{false};
        bool noTint{false};
        bool debug{false};
        bool traceInset{false};
        bool atlas{false};
        bool floatFormat{false};
        uint32_t mismatches{0}; // bit mask, as in the shader
        bool ui{false};
        // Seconds to wait before the first frame (and so before a runtime's viewer opens).
        double sessionDelay{0};
    };

    // --mismatch names, in the shader's bit order.
    const char* const kMismatchNames[] = {"exposure", "shift", "lod", "lag", "shadow"};

    std::atomic<bool> g_quit{false};

    ComPtr<ID3D12Device> g_device;
    ComPtr<ID3D12CommandQueue> g_queue;
    ComPtr<ID3D12DescriptorHeap> g_rtvHeap;
    UINT g_rtvSize{0};
    UINT g_rtvCount{0};
    DXGI_FORMAT g_format{DXGI_FORMAT_UNKNOWN};

    // One allocator per frame in flight, plus a fence to know when the GPU is done with it.
    struct FrameContext {
        ComPtr<ID3D12CommandAllocator> allocator;
        UINT64 fenceValue{0};
    };
    FrameContext g_frames[kFramesInFlight];
    ComPtr<ID3D12GraphicsCommandList> g_list;
    ComPtr<ID3D12Fence> g_fence;
    UINT64 g_fenceValue{0};
    HANDLE g_fenceEvent{nullptr};
    int g_frameSlot{0};

    // With --debug: prints (and clears) the D3D12 debug layer's warnings and errors.
    void PrintDebugMessages() {
        ComPtr<ID3D12InfoQueue> queue;
        if (FAILED(g_device.As(&queue))) {
            return;
        }
        const UINT64 count = queue->GetNumStoredMessages();
        for (UINT64 i = 0; i < count; i++) {
            SIZE_T length = 0;
            queue->GetMessage(i, nullptr, &length);
            std::vector<uint8_t> buffer(length);
            auto* message = (D3D12_MESSAGE*)buffer.data();
            if (SUCCEEDED(queue->GetMessage(i, message, &length)) &&
                message->Severity <= D3D12_MESSAGE_SEVERITY_WARNING) {
                printf("D3D12 %s: %s\n", message->Severity == D3D12_MESSAGE_SEVERITY_WARNING ? "warning" : "error",
                       message->pDescription);
            }
        }
        queue->ClearStoredMessages();
    }

    BOOL WINAPI OnConsoleCtrl(DWORD) {
        g_quit = true;
        return TRUE;
    }

    Options ParseOptions(int argc, char** argv) {
        Options o;
        for (int i = 1; i < argc; i++) {
            const std::string a = argv[i];
            if (a == "--seconds" && i + 1 < argc) {
                o.seconds = atof(argv[++i]);
            } else if (a == "--stereo") {
                o.forceStereo = true;
            } else if (a == "--no-foveated") {
                o.noFoveated = true;
            } else if (a == "--no-layers") {
                o.noLayers = true;
            } else if (a == "--no-tint") {
                o.noTint = true;
            } else if (a == "--debug") {
                o.debug = true;
            } else if (a == "--trace-inset") {
                o.traceInset = true;
            } else if (a == "--atlas") {
                o.atlas = true;
            } else if (a == "--float") {
                o.floatFormat = true;
            } else if (a == "--session-delay" && i + 1 < argc) {
                o.sessionDelay = atof(argv[++i]);
            } else if (a == "--ui") {
                o.ui = true;
            } else if (a == "--mismatch" && i + 1 < argc) {
                // Comma-separated names, or "all".
                std::string list = argv[++i];
                size_t start = 0;
                while (start <= list.size()) {
                    const size_t end = std::min(list.find(',', start), list.size());
                    const std::string name = list.substr(start, end - start);
                    bool known = false;
                    for (uint32_t k = 0; k < sizeof(kMismatchNames) / sizeof(kMismatchNames[0]); k++) {
                        if (name == kMismatchNames[k] || name == "all") {
                            o.mismatches |= 1u << k;
                            known = true;
                        }
                    }
                    if (!known) {
                        printf("Unknown mismatch: %s (exposure, shift, lod, lag, shadow, all)\n", name.c_str());
                        exit(1);
                    }
                    start = end + 1;
                }
            } else {
                printf("Usage: quadtest.exe [--seconds N] [--stereo] [--no-foveated] [--no-layers] [--no-tint] "
                       "[--debug] [--trace-inset] [--atlas] [--float] [--mismatch exposure,shift,lod,lag,shadow|all] "
                       "[--ui] [--session-delay S]\n");
                exit(a == "--help" || a == "-h" ? 0 : 1);
            }
        }
        return o;
    }

    // --ui: the "game window", on its own thread.
    constexpr UINT_PTR kUiTimer = 1;
    POINT g_uiLastCursor{-100000, -100000};
    bool g_uiTracking = false;

    LRESULT CALLBACK UiWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
        const int x = (short)LOWORD(lParam), y = (short)HIWORD(lParam);
        switch (message) {
        case WM_MOUSEMOVE:
            printf("ui: move %d,%d\n", x, y);
            if (!g_uiTracking) {
                TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd, 0};
                g_uiTracking = TrackMouseEvent(&track) != FALSE;
            }
            return 0;
        case WM_MOUSELEAVE:
            printf("ui: leave\n");
            g_uiTracking = false;
            return 0;
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_RBUTTONDOWN:
        case WM_RBUTTONUP:
            printf("ui: %s %s %d,%d\n",
                   message == WM_LBUTTONDOWN || message == WM_LBUTTONUP ? "left" : "right",
                   message == WM_LBUTTONDOWN || message == WM_RBUTTONDOWN ? "down" : "up",
                   x,
                   y);
            return 0;
        case WM_MOUSEWHEEL: {
            POINT p{x, y};
            ScreenToClient(hwnd, &p);
            printf("ui: wheel %d at %ld,%ld\n", (short)HIWORD(wParam), p.x, p.y);
            return 0;
        }
        case WM_TIMER: {
            POINT p{};
            if (GetCursorPos(&p) && ScreenToClient(hwnd, &p) && (p.x != g_uiLastCursor.x || p.y != g_uiLastCursor.y)) {
                g_uiLastCursor = p;
                printf("ui: GetCursorPos %ld,%ld\n", p.x, p.y);
            }
            return 0;
        }
        case WM_CLOSE:
            return 0;
        }
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    void UiWindowThread() {
        WNDCLASSW wc{};
        wc.lpfnWndProc = UiWindowProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"QuadTestUiWindow";
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)GetStockObject(DKGRAY_BRUSH);
        RegisterClassW(&wc);
        RECT rect{0, 0, 960, 540};
        AdjustWindowRect(&rect, WS_OVERLAPPEDWINDOW, FALSE);
        const HWND hwnd = CreateWindowW(L"QuadTestUiWindow",
                                        L"quadtest UI",
                                        WS_OVERLAPPEDWINDOW,
                                        40,
                                        40,
                                        rect.right - rect.left,
                                        rect.bottom - rect.top,
                                        nullptr,
                                        nullptr,
                                        wc.hInstance,
                                        nullptr);
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        SetTimer(hwnd, kUiTimer, 100, nullptr);
        MSG msg;
        while (!g_quit && GetMessageW(&msg, nullptr, 0, 0) > 0) {
            DispatchMessageW(&msg);
        }
    }

    void WaitForGpu(UINT64 value) {
        if (g_fence->GetCompletedValue() < value) {
            CHECK_HR(g_fence->SetEventOnCompletion(value, g_fenceEvent));
            WaitForSingleObject(g_fenceEvent, INFINITE);
        }
    }

    // Starts recording into the next frame slot's allocator.
    ID3D12GraphicsCommandList* BeginCommands() {
        FrameContext& f = g_frames[g_frameSlot];
        WaitForGpu(f.fenceValue);
        CHECK_HR(f.allocator->Reset());
        CHECK_HR(g_list->Reset(f.allocator.Get(), nullptr));
        return g_list.Get();
    }

    void SubmitCommands() {
        CHECK_HR(g_list->Close());
        ID3D12CommandList* lists[] = {g_list.Get()};
        g_queue->ExecuteCommandLists(1, lists);
        g_frames[g_frameSlot].fenceValue = ++g_fenceValue;
        CHECK_HR(g_queue->Signal(g_fence.Get(), g_fenceValue));
        g_frameSlot = (g_frameSlot + 1) % kFramesInFlight;
    }

    D3D12_CPU_DESCRIPTOR_HANDLE AllocateRtv() {
        if (g_rtvCount >= 128) {
            printf("Out of RTV descriptors\n");
            exit(1);
        }
        D3D12_CPU_DESCRIPTOR_HANDLE h = g_rtvHeap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += (SIZE_T)g_rtvCount++ * g_rtvSize;
        return h;
    }

    Swapchain CreateSwapchain(XrSession session, int32_t width, int32_t height) {
        Swapchain sc;
        sc.width = width;
        sc.height = height;
        XrSwapchainCreateInfo ci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        ci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
        ci.format = g_format;
        ci.sampleCount = 1;
        ci.width = width;
        ci.height = height;
        ci.faceCount = 1;
        ci.arraySize = 1;
        ci.mipCount = 1;
        CHECK(xrCreateSwapchain(session, &ci, &sc.handle));
        uint32_t count = 0;
        CHECK(xrEnumerateSwapchainImages(sc.handle, 0, &count, nullptr));
        sc.images.resize(count, {XR_TYPE_SWAPCHAIN_IMAGE_D3D12_KHR});
        CHECK(xrEnumerateSwapchainImages(sc.handle, count, &count, (XrSwapchainImageBaseHeader*)sc.images.data()));
        for (auto& image : sc.images) {
            D3D12_RENDER_TARGET_VIEW_DESC desc{};
            desc.Format = g_format;
            desc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
            const D3D12_CPU_DESCRIPTOR_HANDLE rtv = AllocateRtv();
            g_device->CreateRenderTargetView(image.texture, &desc, rtv);
            sc.rtvs.push_back(rtv);
        }
        return sc;
    }

    uint32_t AcquireAndWait(const Swapchain& sc) {
        uint32_t index;
        XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
        CHECK(xrAcquireSwapchainImage(sc.handle, &ai, &index));
        XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
        wi.timeout = XR_INFINITE_DURATION;
        CHECK(xrWaitSwapchainImage(sc.handle, &wi));
        return index;
    }

    void Release(const Swapchain& sc) {
        XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        CHECK(xrReleaseSwapchainImage(sc.handle, &ri));
    }

    struct Box {
        float x0, y0, x1, y1; // normalised
        float color[4];       // premultiplied
    };

    // A test card for the UI layers: top/bottom halves, a white border and a white marker at the top left.
    std::vector<Box> Card(const float top[4], const float bottom[4]) {
        return {
            {0.0f, 0.0f, 1.0f, 0.5f, {top[0], top[1], top[2], top[3]}},
            {0.0f, 0.5f, 1.0f, 1.0f, {bottom[0], bottom[1], bottom[2], bottom[3]}},
            {0.0f, 0.0f, 1.0f, 0.04f, {1, 1, 1, 1}},
            {0.0f, 0.96f, 1.0f, 1.0f, {1, 1, 1, 1}},
            {0.0f, 0.0f, 0.03f, 1.0f, {1, 1, 1, 1}},
            {0.97f, 0.0f, 1.0f, 1.0f, {1, 1, 1, 1}},
            {0.05f, 0.08f, 0.2f, 0.3f, {1, 1, 1, 1}},
        };
    }

    // Paints every image of a (static) layer swapchain once.
    void Paint(const Swapchain& sc, const std::vector<Box>& boxes) {
        const float clear[4] = {0, 0, 0, 0};
        for (size_t pass = 0; pass < sc.images.size(); pass++) {
            const uint32_t index = AcquireAndWait(sc);
            ID3D12GraphicsCommandList* list = BeginCommands();
            list->ClearRenderTargetView(sc.rtvs[index], clear, 0, nullptr);
            for (const Box& b : boxes) {
                const D3D12_RECT r{(LONG)(b.x0 * sc.width), (LONG)(b.y0 * sc.height), (LONG)(b.x1 * sc.width),
                                   (LONG)(b.y1 * sc.height)};
                list->ClearRenderTargetView(sc.rtvs[index], b.color, 1, &r);
            }
            SubmitCommands();
            Release(sc);
        }
    }

    // Renders one text label per view with GDI into an R8 texture array.
    ComPtr<ID3D12Resource> CreateLabels(const std::vector<std::string>& line1,
                                        const std::vector<std::string>& line2,
                                        ID3D12DescriptorHeap* srvHeap,
                                        ComPtr<ID3D12Resource>& upload) {
        const UINT slices = (UINT)line1.size();
        std::vector<uint8_t> pixels((size_t)kLabelWidth * kLabelHeight * slices);

        HDC dc = CreateCompatibleDC(nullptr);
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = kLabelWidth;
        bi.bmiHeader.biHeight = -kLabelHeight;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        HBITMAP bitmap = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        HGDIOBJ oldBitmap = SelectObject(dc, bitmap);
        HFONT bigFont = CreateFontW(60, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                    CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, FIXED_PITCH, L"Consolas");
        HFONT smallFont = CreateFontW(44, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                      CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, FIXED_PITCH, L"Consolas");
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        for (UINT s = 0; s < slices; s++) {
            memset(bits, 0, (size_t)kLabelWidth * kLabelHeight * 4);
            SelectObject(dc, bigFont);
            TextOutA(dc, 8, 4, line1[s].c_str(), (int)line1[s].size());
            SelectObject(dc, smallFont);
            TextOutA(dc, 8, 72, line2[s].c_str(), (int)line2[s].size());
            GdiFlush();
            const uint8_t* src = (const uint8_t*)bits;
            for (int p = 0; p < kLabelWidth * kLabelHeight; p++) {
                pixels[(size_t)s * kLabelWidth * kLabelHeight + p] = src[p * 4 + 1];
            }
        }
        SelectObject(dc, oldBitmap);
        DeleteObject(bigFont);
        DeleteObject(smallFont);
        DeleteObject(bitmap);
        DeleteDC(dc);

        D3D12_HEAP_PROPERTIES defaultHeap{D3D12_HEAP_TYPE_DEFAULT};
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = kLabelWidth;
        desc.Height = kLabelHeight;
        desc.DepthOrArraySize = (UINT16)slices;
        desc.MipLevels = 1;
        desc.Format = DXGI_FORMAT_R8_UNORM;
        desc.SampleDesc.Count = 1;
        ComPtr<ID3D12Resource> texture;
        CHECK_HR(g_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &desc,
                                                   D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&texture)));

        // Row pitch 1024 is already 256-byte aligned and each slice is 512-byte aligned.
        const UINT64 sliceBytes = (UINT64)kLabelWidth * kLabelHeight;
        D3D12_HEAP_PROPERTIES uploadHeap{D3D12_HEAP_TYPE_UPLOAD};
        D3D12_RESOURCE_DESC bufferDesc{};
        bufferDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bufferDesc.Width = sliceBytes * slices;
        bufferDesc.Height = 1;
        bufferDesc.DepthOrArraySize = 1;
        bufferDesc.MipLevels = 1;
        bufferDesc.SampleDesc.Count = 1;
        bufferDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        CHECK_HR(g_device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &bufferDesc,
                                                   D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upload)));
        void* mapped = nullptr;
        CHECK_HR(upload->Map(0, nullptr, &mapped));
        memcpy(mapped, pixels.data(), pixels.size());
        upload->Unmap(0, nullptr);

        ID3D12GraphicsCommandList* list = BeginCommands();
        for (UINT s = 0; s < slices; s++) {
            D3D12_TEXTURE_COPY_LOCATION dst{texture.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
            dst.SubresourceIndex = s;
            D3D12_TEXTURE_COPY_LOCATION src{upload.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
            src.PlacedFootprint.Offset = sliceBytes * s;
            src.PlacedFootprint.Footprint = {DXGI_FORMAT_R8_UNORM, (UINT)kLabelWidth, (UINT)kLabelHeight, 1,
                                             (UINT)kLabelWidth};
            list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        }
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = texture.Get();
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        list->ResourceBarrier(1, &barrier);
        SubmitCommands();

        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = DXGI_FORMAT_R8_UNORM;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture2DArray.MipLevels = 1;
        srv.Texture2DArray.ArraySize = slices;
        g_device->CreateShaderResourceView(texture.Get(), &srv, srvHeap->GetCPUDescriptorHandleForHeapStart());
        return texture;
    }

    ComPtr<ID3DBlob> Compile(const char* entry, const char* target) {
        ComPtr<ID3DBlob> code, errors;
        const HRESULT hr = D3DCompile(kShader, sizeof(kShader) - 1, "quadtest.hlsl", nullptr, nullptr, entry, target,
                                      D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
        if (FAILED(hr)) {
            printf("Shader %s failed: %s\n", entry, errors ? (const char*)errors->GetBufferPointer() : "?");
            exit(1);
        }
        return code;
    }

    float DegreesOf(float radians) {
        return radians * kRadToDeg;
    }

    void PrintFov(const char* prefix, const XrFovf& fov) {
        printf("%sL %6.1f R %6.1f U %6.1f D %6.1f", prefix, DegreesOf(fov.angleLeft), DegreesOf(fov.angleRight),
               DegreesOf(fov.angleUp), DegreesOf(fov.angleDown));
    }

} // namespace

int main(int argc, char** argv) {
    const Options options = ParseOptions(argc, argv);
    SetConsoleCtrlHandler(OnConsoleCtrl, TRUE);
    setvbuf(stdout, nullptr, _IONBF, 0);

    // Instance, with whatever of our optional extensions the runtime has.
    uint32_t extensionCount = 0;
    CHECK(xrEnumerateInstanceExtensionProperties(nullptr, 0, &extensionCount, nullptr));
    std::vector<XrExtensionProperties> available(extensionCount, {XR_TYPE_EXTENSION_PROPERTIES});
    CHECK(xrEnumerateInstanceExtensionProperties(nullptr, extensionCount, &extensionCount, available.data()));
    auto hasExtension = [&](const char* name) {
        for (const auto& e : available) {
            if (strcmp(e.extensionName, name) == 0) {
                return true;
            }
        }
        return false;
    };
    if (!hasExtension(XR_KHR_D3D12_ENABLE_EXTENSION_NAME)) {
        printf("The runtime does not support D3D12\n");
        return 1;
    }
    const bool hasQuadViews = hasExtension(XR_VARJO_QUAD_VIEWS_EXTENSION_NAME);
    const bool hasFoveated = hasExtension(XR_VARJO_FOVEATED_RENDERING_EXTENSION_NAME);
    const bool hasCylinder = hasExtension(XR_KHR_COMPOSITION_LAYER_CYLINDER_EXTENSION_NAME);
    std::vector<const char*> extensions{XR_KHR_D3D12_ENABLE_EXTENSION_NAME};
    if (hasQuadViews && !options.forceStereo) {
        extensions.push_back(XR_VARJO_QUAD_VIEWS_EXTENSION_NAME);
    }
    if (hasQuadViews && hasFoveated && !options.forceStereo && !options.noFoveated) {
        extensions.push_back(XR_VARJO_FOVEATED_RENDERING_EXTENSION_NAME);
    }
    if (hasCylinder) {
        extensions.push_back(XR_KHR_COMPOSITION_LAYER_CYLINDER_EXTENSION_NAME);
    }
    auto enabled = [&](const char* name) {
        for (const char* e : extensions) {
            if (strcmp(e, name) == 0) {
                return true;
            }
        }
        return false;
    };

    XrInstanceCreateInfo ici{XR_TYPE_INSTANCE_CREATE_INFO};
    strcpy_s(ici.applicationInfo.applicationName, "PhantomHMD quadtest");
    ici.applicationInfo.applicationVersion = 1;
    strcpy_s(ici.applicationInfo.engineName, "quadtest");
    ici.applicationInfo.apiVersion = XR_API_VERSION_1_0;
    ici.enabledExtensionCount = (uint32_t)extensions.size();
    ici.enabledExtensionNames = extensions.data();
    XrInstance instance;
    CHECK(xrCreateInstance(&ici, &instance));

    XrInstanceProperties instanceProperties{XR_TYPE_INSTANCE_PROPERTIES};
    CHECK(xrGetInstanceProperties(instance, &instanceProperties));
    printf("Runtime: %s %u.%u.%u\n", instanceProperties.runtimeName,
           XR_VERSION_MAJOR(instanceProperties.runtimeVersion), XR_VERSION_MINOR(instanceProperties.runtimeVersion),
           XR_VERSION_PATCH(instanceProperties.runtimeVersion));
    printf("Extensions: quad_views %s, foveated_rendering %s, cylinder %s\n",
           hasQuadViews ? (enabled(XR_VARJO_QUAD_VIEWS_EXTENSION_NAME) ? "enabled" : "available, not enabled")
                        : "not available",
           hasFoveated ? (enabled(XR_VARJO_FOVEATED_RENDERING_EXTENSION_NAME) ? "enabled" : "available, not enabled")
                       : "not available",
           hasCylinder ? "enabled" : "not available");

    XrSystemGetInfo sgi{XR_TYPE_SYSTEM_GET_INFO};
    sgi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    XrSystemId systemId;
    CHECK(xrGetSystem(instance, &sgi, &systemId));

    XrSystemFoveatedRenderingPropertiesVARJO foveatedProperties{XR_TYPE_SYSTEM_FOVEATED_RENDERING_PROPERTIES_VARJO};
    XrSystemProperties systemProperties{XR_TYPE_SYSTEM_PROPERTIES};
    if (enabled(XR_VARJO_FOVEATED_RENDERING_EXTENSION_NAME)) {
        systemProperties.next = &foveatedProperties;
    }
    CHECK(xrGetSystemProperties(instance, systemId, &systemProperties));
    printf("System: %s (vendor 0x%x), max swapchain %ux%u\n", systemProperties.systemName,
           systemProperties.vendorId, systemProperties.graphicsProperties.maxSwapchainImageWidth,
           systemProperties.graphicsProperties.maxSwapchainImageHeight);
    if (enabled(XR_VARJO_FOVEATED_RENDERING_EXTENSION_NAME)) {
        printf("supportsFoveatedRendering: %s\n", foveatedProperties.supportsFoveatedRendering ? "true" : "false");
    }

    // View configuration: quad if the runtime offers it, otherwise stereo.
    uint32_t configCount = 0;
    CHECK(xrEnumerateViewConfigurations(instance, systemId, 0, &configCount, nullptr));
    std::vector<XrViewConfigurationType> configs(configCount);
    CHECK(xrEnumerateViewConfigurations(instance, systemId, configCount, &configCount, configs.data()));
    bool quadOffered = false;
    printf("View configurations:");
    for (auto c : configs) {
        printf(" %s", c == XR_VIEW_CONFIGURATION_TYPE_PRIMARY_QUAD_VARJO ? "PRIMARY_QUAD_VARJO"
                      : c == XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO   ? "PRIMARY_STEREO"
                                                                         : std::to_string((int)c).c_str());
        quadOffered |= c == XR_VIEW_CONFIGURATION_TYPE_PRIMARY_QUAD_VARJO;
    }
    printf("\n");
    const bool quad = quadOffered && enabled(XR_VARJO_QUAD_VIEWS_EXTENSION_NAME);
    const XrViewConfigurationType viewConfig =
        quad ? XR_VIEW_CONFIGURATION_TYPE_PRIMARY_QUAD_VARJO : XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    const bool foveated =
        quad && enabled(XR_VARJO_FOVEATED_RENDERING_EXTENSION_NAME) && foveatedProperties.supportsFoveatedRendering;
    const uint32_t viewCount = quad ? 4 : 2;
    const char* modeName = foveated ? "QUAD FOVEATED" : quad ? "QUAD FIXED" : "STEREO";
    printf("Mode: %s\n", modeName);
    if (options.mismatches) {
        printf("Mismatches in the inner views:");
        for (uint32_t k = 0; k < sizeof(kMismatchNames) / sizeof(kMismatchNames[0]); k++) {
            if (options.mismatches & (1u << k)) {
                printf(" %s", kMismatchNames[k]);
            }
        }
        printf("%s\n", quad ? "" : " (ignored: no quad views)");
    }

    uint32_t n = 0;
    CHECK(xrEnumerateViewConfigurationViews(instance, systemId, viewConfig, 0, &n, nullptr));
    if (n != viewCount) {
        printf("Expected %u views, the runtime reports %u\n", viewCount, n);
        return 1;
    }
    std::vector<XrViewConfigurationView> configViews(n, {XR_TYPE_VIEW_CONFIGURATION_VIEW});
    CHECK(xrEnumerateViewConfigurationViews(instance, systemId, viewConfig, n, &n, configViews.data()));
    std::vector<XrViewConfigurationView> foveatedViews(n, {XR_TYPE_VIEW_CONFIGURATION_VIEW});
    std::vector<XrFoveatedViewConfigurationViewVARJO> foveatedChain(
        n, {XR_TYPE_FOVEATED_VIEW_CONFIGURATION_VIEW_VARJO});
    if (foveated) {
        for (uint32_t i = 0; i < n; i++) {
            foveatedChain[i].foveatedRenderingActive = XR_TRUE;
            foveatedViews[i].next = &foveatedChain[i];
        }
        CHECK(xrEnumerateViewConfigurationViews(instance, systemId, viewConfig, n, &n, foveatedViews.data()));
    }
    for (uint32_t i = 0; i < n; i++) {
        printf("View %u %-11s recommended %ux%u (max %ux%u)", i, quad ? kViewNames[i] : kStereoNames[i],
               configViews[i].recommendedImageRectWidth, configViews[i].recommendedImageRectHeight,
               configViews[i].maxImageRectWidth, configViews[i].maxImageRectHeight);
        if (foveated) {
            printf(", foveated %ux%u", foveatedViews[i].recommendedImageRectWidth,
                   foveatedViews[i].recommendedImageRectHeight);
        }
        printf("\n");
    }
    const std::vector<XrViewConfigurationView>& sizes = foveated ? foveatedViews : configViews;

    // D3D12 device on the runtime's adapter.
    PFN_xrGetD3D12GraphicsRequirementsKHR getRequirements;
    CHECK(xrGetInstanceProcAddr(instance, "xrGetD3D12GraphicsRequirementsKHR",
                                (PFN_xrVoidFunction*)&getRequirements));
    XrGraphicsRequirementsD3D12KHR requirements{XR_TYPE_GRAPHICS_REQUIREMENTS_D3D12_KHR};
    CHECK(getRequirements(instance, systemId, &requirements));

    if (options.debug) {
        ComPtr<ID3D12Debug> debug;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) {
            debug->EnableDebugLayer();
            printf("D3D12 debug layer enabled\n");
        } else {
            printf("D3D12 debug layer not available (install the Graphics Tools optional feature)\n");
        }
    }
    ComPtr<IDXGIFactory4> factory;
    CHECK_HR(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    ComPtr<IDXGIAdapter1> adapter;
    CHECK_HR(factory->EnumAdapterByLuid(requirements.adapterLuid, IID_PPV_ARGS(&adapter)));
    {
        DXGI_ADAPTER_DESC1 desc;
        adapter->GetDesc1(&desc);
        printf("Adapter: %ls\n", desc.Description);
    }
    CHECK_HR(D3D12CreateDevice(adapter.Get(), requirements.minFeatureLevel, IID_PPV_ARGS(&g_device)));
    D3D12_COMMAND_QUEUE_DESC queueDesc{D3D12_COMMAND_LIST_TYPE_DIRECT};
    CHECK_HR(g_device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&g_queue)));
    for (auto& f : g_frames) {
        CHECK_HR(g_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&f.allocator)));
    }
    CHECK_HR(g_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_frames[0].allocator.Get(), nullptr,
                                         IID_PPV_ARGS(&g_list)));
    CHECK_HR(g_list->Close());
    CHECK_HR(g_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_fence)));
    g_fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    D3D12_DESCRIPTOR_HEAP_DESC rtvHeapDesc{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 128};
    CHECK_HR(g_device->CreateDescriptorHeap(&rtvHeapDesc, IID_PPV_ARGS(&g_rtvHeap)));
    g_rtvSize = g_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    ComPtr<ID3D12DescriptorHeap> srvHeap;
    D3D12_DESCRIPTOR_HEAP_DESC srvHeapDesc{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1,
                                           D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
    CHECK_HR(g_device->CreateDescriptorHeap(&srvHeapDesc, IID_PPV_ARGS(&srvHeap)));

    // Session.
    XrGraphicsBindingD3D12KHR binding{XR_TYPE_GRAPHICS_BINDING_D3D12_KHR};
    binding.device = g_device.Get();
    binding.queue = g_queue.Get();
    XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO};
    sci.next = &binding;
    sci.systemId = systemId;
    XrSession session;
    CHECK(xrCreateSession(instance, &sci, &session));

    uint32_t formatCount = 0;
    CHECK(xrEnumerateSwapchainFormats(session, 0, &formatCount, nullptr));
    std::vector<int64_t> formats(formatCount);
    CHECK(xrEnumerateSwapchainFormats(session, formatCount, &formatCount, formats.data()));
    g_format = (DXGI_FORMAT)formats[0];
    for (const DXGI_FORMAT preferred : {DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB}) {
        for (auto f : formats) {
            if (f == preferred) {
                g_format = preferred;
            }
        }
    }
    // --float: a half-float swapchain (linear values), as HDR renderers use.
    if (options.floatFormat) {
        for (auto f : formats) {
            if (f == DXGI_FORMAT_R16G16B16A16_FLOAT) {
                g_format = DXGI_FORMAT_R16G16B16A16_FLOAT;
            }
        }
    }
    printf("Swapchain format: %d\n", (int)g_format);

    XrReferenceSpaceCreateInfo rci{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    rci.poseInReferenceSpace.orientation.w = 1;
    rci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    XrSpace localSpace, viewSpace, gazeSpace = XR_NULL_HANDLE;
    CHECK(xrCreateReferenceSpace(session, &rci, &localSpace));
    rci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    CHECK(xrCreateReferenceSpace(session, &rci, &viewSpace));
    if (foveated) {
        rci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_COMBINED_EYE_VARJO;
        const XrResult r = xrCreateReferenceSpace(session, &rci, &gazeSpace);
        if (XR_FAILED(r)) {
            printf("COMBINED_EYE_VARJO space not available (%d)\n", (int)r);
            gazeSpace = XR_NULL_HANDLE;
        }
    }

    // Pipeline: a full-screen triangle and the ray-casting pixel shader.
    ComPtr<ID3D12RootSignature> rootSignature;
    {
        D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0};
        D3D12_ROOT_PARAMETER params[2]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants.Num32BitValues = sizeof(ViewConstants) / 4;
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable.NumDescriptorRanges = 1;
        params[1].DescriptorTable.pDescriptorRanges = &range;
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_STATIC_SAMPLER_DESC sampler{};
        sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.MaxLOD = D3D12_FLOAT32_MAX;
        sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_ROOT_SIGNATURE_DESC desc{2, params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE};
        ComPtr<ID3DBlob> blob, errors;
        CHECK_HR(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors));
        CHECK_HR(g_device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                               IID_PPV_ARGS(&rootSignature)));
    }
    ComPtr<ID3D12PipelineState> pipeline;
    {
        ComPtr<ID3DBlob> vs = Compile("vsmain", "vs_5_0");
        ComPtr<ID3DBlob> ps = Compile("psmain", "ps_5_0");
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = rootSignature.Get();
        desc.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
        desc.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
        desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        desc.SampleMask = UINT_MAX;
        desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        desc.RasterizerState.DepthClipEnable = TRUE;
        desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        desc.NumRenderTargets = 1;
        desc.RTVFormats[0] = g_format;
        desc.SampleDesc.Count = 1;
        CHECK_HR(g_device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&pipeline)));
    }

    // Swapchains: one per view (or, with --atlas, one per left/right pair of views, side by side), plus the UI layers.
    std::vector<Swapchain> viewSwapchains;
    uint32_t viewSwapchain[kMaxViews]{};  // index in viewSwapchains
    XrRect2Di viewRect[kMaxViews]{};
    std::vector<std::string> labelLine1, labelLine2;
    for (uint32_t i = 0; i < viewCount; i++) {
        const int32_t width = (int32_t)sizes[i].recommendedImageRectWidth;
        const int32_t height = (int32_t)sizes[i].recommendedImageRectHeight;
        if (options.atlas) {
            if (i % 2 == 0) {
                const int32_t pairWidth = std::max(width, (int32_t)sizes[i + 1].recommendedImageRectWidth);
                const int32_t pairHeight = std::max(height, (int32_t)sizes[i + 1].recommendedImageRectHeight);
                viewSwapchains.push_back(CreateSwapchain(session, 2 * pairWidth, pairHeight));
            }
            viewSwapchain[i] = (uint32_t)viewSwapchains.size() - 1;
            viewRect[i] = {{(int32_t)(i % 2) * (viewSwapchains.back().width / 2), 0}, {width, height}};
        } else {
            viewSwapchains.push_back(CreateSwapchain(session, width, height));
            viewSwapchain[i] = i;
            viewRect[i] = {{0, 0}, {width, height}};
        }
        char text[128];
        sprintf_s(text, "VIEW %u  %s", i, quad ? kViewNames[i] : kStereoNames[i]);
        labelLine1.push_back(text);
        sprintf_s(text, "%dx%d  %s%s", width, height, modeName, options.atlas ? "  atlas" : "");
        labelLine2.push_back(text);
    }
    ComPtr<ID3D12Resource> labelUpload;
    ComPtr<ID3D12Resource> labels = CreateLabels(labelLine1, labelLine2, srvHeap.Get(), labelUpload);

    Swapchain worldQuad, headQuad, cylinder, uiQuad;
    if (options.ui) {
        // Per monitor aware, so the window's client area is 960x540 physical pixels.
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        uiQuad = CreateSwapchain(session, 1920, 1080);
        std::thread(UiWindowThread).detach();
    }
    if (!options.noLayers) {
        worldQuad = CreateSwapchain(session, 512, 320);
        headQuad = CreateSwapchain(session, 256, 128);
        if (hasCylinder) {
            cylinder = CreateSwapchain(session, 1024, 256);
        }
    }

    if (options.sessionDelay > 0) {
        printf("Waiting %.1f s before the first frame\n", options.sessionDelay);
        Sleep((DWORD)(options.sessionDelay * 1000));
    }
    bool running = false, exitRequested = false, painted = false, exitSent = false;
    const auto start = std::chrono::steady_clock::now();
    auto lastPrint = start;
    uint64_t frames = 0, framesAtLastPrint = 0;
    XrTime firstDisplayTime = 0;

    printf("Running (Ctrl+C to stop)\n");
    while (!exitRequested) {
        XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
        while (xrPollEvent(instance, &event) == XR_SUCCESS) {
            if (event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
                const XrSessionState state = ((XrEventDataSessionStateChanged*)&event)->state;
                if (state == XR_SESSION_STATE_READY) {
                    XrSessionBeginInfo bi{XR_TYPE_SESSION_BEGIN_INFO};
                    bi.primaryViewConfigurationType = viewConfig;
                    CHECK(xrBeginSession(session, &bi));
                    running = true;
                } else if (state == XR_SESSION_STATE_STOPPING) {
                    CHECK(xrEndSession(session));
                    running = false;
                    exitRequested = true;
                } else if (state == XR_SESSION_STATE_EXITING || state == XR_SESSION_STATE_LOSS_PENDING) {
                    exitRequested = true;
                }
            } else if (event.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
                exitRequested = true;
            }
            event = {XR_TYPE_EVENT_DATA_BUFFER};
        }
        if (!running) {
            Sleep(10);
            continue;
        }
        const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        if (!exitSent && (g_quit || (options.seconds > 0 && elapsed > options.seconds))) {
            xrRequestExitSession(session);
            exitSent = true;
        }

        if (!painted && !options.noLayers) {
            const float red[4] = {0.8f, 0.1f, 0.1f, 1}, yellow[4] = {0.9f, 0.8f, 0.1f, 1};
            auto world = Card(red, yellow);
            world.push_back({0.4f, 0.0f, 0.6f, 1.0f, {0, 0, 0, 0}});              // transparent band
            world.push_back({0.75f, 0.2f, 0.9f, 0.8f, {0.5f, 0.5f, 0.5f, 0.5f}}); // 50% white, premultiplied
            Paint(worldQuad, world);
            const float green[4] = {0.1f, 0.7f, 0.2f, 1}, darkGreen[4] = {0.0f, 0.3f, 0.1f, 1};
            Paint(headQuad, Card(green, darkGreen));
            if (cylinder.handle != XR_NULL_HANDLE) {
                const float blue[4] = {0.1f, 0.3f, 0.9f, 1}, cyan[4] = {0.1f, 0.8f, 0.8f, 1};
                auto c = Card(blue, cyan);
                for (int i = 1; i < 8; i++) {
                    c.push_back({i / 8.f - 0.003f, 0.0f, i / 8.f + 0.003f, 1.0f, {1, 1, 1, 1}});
                }
                Paint(cylinder, c);
            }
        }
        if (!painted && uiQuad.handle != XR_NULL_HANDLE) {
            // A grid of tenths, so the viewer shows where the UI is.
            const float grey[4] = {0.25f, 0.25f, 0.3f, 1}, darkGrey[4] = {0.15f, 0.15f, 0.2f, 1};
            auto c = Card(grey, darkGrey);
            for (int i = 1; i < 10; i++) {
                c.push_back({i / 10.f - 0.001f, 0.0f, i / 10.f + 0.001f, 1.0f, {0.8f, 0.8f, 0.8f, 1}});
                c.push_back({0.0f, i / 10.f - 0.002f, 1.0f, i / 10.f + 0.002f, {0.8f, 0.8f, 0.8f, 1}});
            }
            Paint(uiQuad, c);
        }
        painted = true;

        XrFrameState frameState{XR_TYPE_FRAME_STATE};
        CHECK(xrWaitFrame(session, nullptr, &frameState));
        CHECK(xrBeginFrame(session, nullptr));
        if (firstDisplayTime == 0) {
            firstDisplayTime = frameState.predictedDisplayTime;
        }

        XrViewLocateFoveatedRenderingVARJO foveatedLocate{XR_TYPE_VIEW_LOCATE_FOVEATED_RENDERING_VARJO};
        foveatedLocate.foveatedRenderingActive = XR_TRUE;
        XrViewLocateInfo locateInfo{XR_TYPE_VIEW_LOCATE_INFO};
        locateInfo.next = foveated ? &foveatedLocate : nullptr;
        locateInfo.viewConfigurationType = viewConfig;
        locateInfo.displayTime = frameState.predictedDisplayTime;
        locateInfo.space = localSpace;
        XrViewState viewState{XR_TYPE_VIEW_STATE};
        XrView views[kMaxViews] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}, {XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
        uint32_t located = 0;
        CHECK(xrLocateViews(session, &locateInfo, &viewState, viewCount, &located, views));
        if (options.traceInset && located > 2) {
            // The left inner view's centre each time it moves, with a QPC timestamp, to measure gaze latency.
            static float lastX = 1e9f, lastY = 1e9f;
            const float x = DegreesOf((views[2].fov.angleLeft + views[2].fov.angleRight) / 2);
            const float y = DegreesOf((views[2].fov.angleDown + views[2].fov.angleUp) / 2);
            if (x != lastX || y != lastY) {
                LARGE_INTEGER qpc{};
                QueryPerformanceCounter(&qpc);
                printf("inset %lld %.2f %.2f\n", (long long)qpc.QuadPart, x, y);
                lastX = x;
                lastY = y;
            }
        }

        const auto now = std::chrono::steady_clock::now();
        if (std::chrono::duration<double>(now - lastPrint).count() >= 1.0) {
            const double fps = (frames - framesAtLastPrint) / std::chrono::duration<double>(now - lastPrint).count();
            lastPrint = now;
            framesAtLastPrint = frames;
            if (options.debug) {
                PrintDebugMessages();
            }
            const XrPosef& p = views[0].pose;
            printf("t=%.1f fps=%.1f frame=%llu render=%d q=%.3f %.3f %.3f %.3f p=%.3f %.3f %.3f\n", elapsed, fps,
                   (unsigned long long)frames, (int)frameState.shouldRender, p.orientation.x, p.orientation.y,
                   p.orientation.z, p.orientation.w, p.position.x, p.position.y, p.position.z);
            for (uint32_t i = 0; i < located; i++) {
                printf("  view %u", i);
                PrintFov(" fov ", views[i].fov);
                printf("  pos %.3f %.3f %.3f\n", views[i].pose.position.x, views[i].pose.position.y,
                       views[i].pose.position.z);
            }
            if (gazeSpace != XR_NULL_HANDLE) {
                XrSpaceLocation gaze{XR_TYPE_SPACE_LOCATION};
                if (XR_SUCCEEDED(xrLocateSpace(gazeSpace, viewSpace, frameState.predictedDisplayTime, &gaze))) {
                    const XrQuaternionf& q = gaze.pose.orientation;
                    // Gaze direction = orientation applied to -Z.
                    const float dx = -(2 * (q.x * q.z + q.w * q.y));
                    const float dy = -(2 * (q.y * q.z - q.w * q.x));
                    const float dz = -(1 - 2 * (q.x * q.x + q.y * q.y));
                    printf("  gaze %s yaw %.1f pitch %.1f\n",
                           (gaze.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) ? "valid" : "invalid",
                           DegreesOf(atan2f(dx, -dz)), DegreesOf(asinf(std::max(-1.f, std::min(1.f, dy)))));
                }
            }
        }

        std::vector<XrCompositionLayerProjectionView> projectionViews(viewCount,
                                                                      {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW});
        if (frameState.shouldRender) {
            uint32_t indices[kMaxViews];
            for (uint32_t s = 0; s < viewSwapchains.size(); s++) {
                indices[s] = AcquireAndWait(viewSwapchains[s]);
            }
            ID3D12GraphicsCommandList* list = BeginCommands();
            list->SetGraphicsRootSignature(rootSignature.Get());
            list->SetPipelineState(pipeline.Get());
            ID3D12DescriptorHeap* heaps[] = {srvHeap.Get()};
            list->SetDescriptorHeaps(1, heaps);
            list->SetGraphicsRootDescriptorTable(1, srvHeap->GetGPUDescriptorHandleForHeapStart());
            list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            const float time = (float)((frameState.predictedDisplayTime - firstDisplayTime) / 1e9);
            for (uint32_t i = 0; i < viewCount; i++) {
                const Swapchain& sc = viewSwapchains[viewSwapchain[i]];
                const XrRect2Di& rect = viewRect[i];
                const XrQuaternionf& q = views[i].pose.orientation;
                const XrVector3f& o = views[i].pose.position;
                ViewConstants c{};
                c.row0[0] = 1 - 2 * (q.y * q.y + q.z * q.z);
                c.row0[1] = 2 * (q.x * q.y - q.z * q.w);
                c.row0[2] = 2 * (q.x * q.z + q.y * q.w);
                c.row0[3] = o.x;
                c.row1[0] = 2 * (q.x * q.y + q.z * q.w);
                c.row1[1] = 1 - 2 * (q.x * q.x + q.z * q.z);
                c.row1[2] = 2 * (q.y * q.z - q.x * q.w);
                c.row1[3] = o.y;
                c.row2[0] = 2 * (q.x * q.z - q.y * q.w);
                c.row2[1] = 2 * (q.y * q.z + q.x * q.w);
                c.row2[2] = 1 - 2 * (q.x * q.x + q.y * q.y);
                c.row2[3] = o.z;
                c.tans[0] = tanf(views[i].fov.angleLeft);
                c.tans[1] = tanf(views[i].fov.angleRight);
                c.tans[2] = tanf(views[i].fov.angleUp);
                c.tans[3] = tanf(views[i].fov.angleDown);
                const float* tint = kTints[i];
                c.tint[0] = tint[0];
                c.tint[1] = tint[1];
                c.tint[2] = tint[2];
                c.tint[3] = options.noTint ? 0.f : 1.f;
                c.misc[0] = time;
                c.misc[1] = (float)(frames % 1000000);
                c.misc[2] = (float)i;
                c.misc[3] = quad && i >= 2 ? (float)options.mismatches : 0.f;
                c.size[0] = (float)rect.extent.width;
                c.size[1] = (float)rect.extent.height;
                c.size[2] = (float)rect.offset.x;
                c.size[3] = (float)rect.offset.y;
                list->SetGraphicsRoot32BitConstants(0, sizeof(c) / 4, &c, 0);
                const D3D12_VIEWPORT viewport{(float)rect.offset.x,
                                              (float)rect.offset.y,
                                              (float)rect.extent.width,
                                              (float)rect.extent.height,
                                              0,
                                              1};
                const D3D12_RECT scissor{rect.offset.x,
                                         rect.offset.y,
                                         rect.offset.x + rect.extent.width,
                                         rect.offset.y + rect.extent.height};
                list->RSSetViewports(1, &viewport);
                list->RSSetScissorRects(1, &scissor);
                list->OMSetRenderTargets(1, &sc.rtvs[indices[viewSwapchain[i]]], FALSE, nullptr);
                list->DrawInstanced(3, 1, 0, 0);

                projectionViews[i].pose = views[i].pose;
                projectionViews[i].fov = views[i].fov;
                projectionViews[i].subImage.swapchain = sc.handle;
                projectionViews[i].subImage.imageRect = rect;
            }
            SubmitCommands();
            for (uint32_t s = 0; s < viewSwapchains.size(); s++) {
                Release(viewSwapchains[s]);
            }
        }

        XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
        projection.space = localSpace;
        projection.viewCount = viewCount;
        projection.views = projectionViews.data();

        // World-locked quad 1.5 m ahead and a little low, 0.8 x 0.5 m.
        XrCompositionLayerQuad world{XR_TYPE_COMPOSITION_LAYER_QUAD};
        world.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
        world.space = localSpace;
        world.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
        world.subImage.swapchain = worldQuad.handle;
        world.subImage.imageRect = {{0, 0}, {worldQuad.width, worldQuad.height}};
        world.pose = {{0, 0, 0, 1}, {0.5f, -0.5f, -1.5f}};
        world.size = {0.8f, 0.5f};

        // Head-locked quad, lower left, 1 m ahead.
        XrCompositionLayerQuad head{XR_TYPE_COMPOSITION_LAYER_QUAD};
        head.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
        head.space = viewSpace;
        head.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
        head.subImage.swapchain = headQuad.handle;
        head.subImage.imageRect = {{0, 0}, {headQuad.width, headQuad.height}};
        head.pose = {{0, 0, 0, 1}, {-0.35f, -0.3f, -1.0f}};
        head.size = {0.3f, 0.15f};

        // Cylinder around the start position, radius 2 m, 1.2 rad wide, 0.5 m tall, raised 0.7 m.
        XrCompositionLayerCylinderKHR cyl{XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR};
        cyl.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
        cyl.space = localSpace;
        cyl.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
        cyl.subImage.swapchain = cylinder.handle;
        cyl.subImage.imageRect = {{0, 0}, {cylinder.width, cylinder.height}};
        cyl.pose = {{0, 0, 0, 1}, {0, 0.7f, 0}};
        cyl.radius = 2.f;
        cyl.centralAngle = 1.2f;
        cyl.aspectRatio = 4.8f;

        // --ui: the UI, 1 m ahead, 1.0 x 0.5625 m (16:9).
        XrCompositionLayerQuad ui{XR_TYPE_COMPOSITION_LAYER_QUAD};
        ui.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
        ui.space = localSpace;
        ui.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
        ui.subImage.swapchain = uiQuad.handle;
        ui.subImage.imageRect = {{0, 0}, {uiQuad.width, uiQuad.height}};
        ui.pose = {{0, 0, 0, 1}, {0, 0, -1.f}};
        ui.size = {1.f, 0.5625f};

        std::vector<const XrCompositionLayerBaseHeader*> layers;
        if (frameState.shouldRender) {
            layers.push_back((const XrCompositionLayerBaseHeader*)&projection);
            if (!options.noLayers) {
                if (cylinder.handle != XR_NULL_HANDLE) {
                    layers.push_back((const XrCompositionLayerBaseHeader*)&cyl);
                }
                layers.push_back((const XrCompositionLayerBaseHeader*)&world);
                layers.push_back((const XrCompositionLayerBaseHeader*)&head);
            }
            if (uiQuad.handle != XR_NULL_HANDLE) {
                layers.push_back((const XrCompositionLayerBaseHeader*)&ui);
            }
        }
        XrFrameEndInfo endInfo{XR_TYPE_FRAME_END_INFO};
        endInfo.displayTime = frameState.predictedDisplayTime;
        endInfo.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
        endInfo.layerCount = (uint32_t)layers.size();
        endInfo.layers = layers.data();
        CHECK(xrEndFrame(session, &endInfo));
        frames++;
    }

    printf("Frames: %llu\n", (unsigned long long)frames);
    WaitForGpu(g_fenceValue);
    if (options.debug) {
        PrintDebugMessages();
    }
    for (auto& sc : viewSwapchains) {
        xrDestroySwapchain(sc.handle);
    }
    for (auto* sc : {&worldQuad, &headQuad, &cylinder, &uiQuad}) {
        if (sc->handle != XR_NULL_HANDLE) {
            xrDestroySwapchain(sc->handle);
        }
    }
    xrDestroySession(session);
    xrDestroyInstance(instance);
    CloseHandle(g_fenceEvent);
    return 0;
}
