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

// Varjo quad views (XR_VARJO_quad_views, XR_VARJO_foveated_rendering, and OpenXR 1.1's
// PRIMARY_STEREO_WITH_FOVEATED_INSET, which is the same thing).
//
// Views 0/1 are the outer (context) views of the left/right eye, views 2/3 the inner (focus) views. All views of an
// eye share its pose; the inner views have a smaller FOV. OVRNull only knows stereo, so xrEndFrame() composites each
// eye's inner view over its outer view into a runtime-owned texture, and submits that as the eye's image.

#include "pch.h"

#ifdef PHANTOM_HMD

#include "log.h"
#include "runtime.h"
#include "utils.h"

#include "QuadComposePS.h"
#include "ViewerOverlayPS.h"
#include "ViewerBlitPS.h"

namespace virtualdesktop_openxr {

    using namespace virtualdesktop_openxr::log;
    using namespace virtualdesktop_openxr::utils;
    using namespace xr::math;

    namespace {

        // The pixel densities and inner FOV fractions come from the headset preset (emulator/presets.h).

        // The composited image keeps the inner view's pixel density, within these limits.
        constexpr float k_maxCompositeScale = 4.f;
        constexpr uint32_t k_maxCompositeSize = 8192;

        constexpr float k_outlineColor[3] = {1.f, 0.f, 1.f};
        constexpr float k_outlineWidth = 2.f;
        constexpr float k_tintColor[3] = {0.f, 1.f, 0.4f};
        constexpr float k_tintStrength = 0.3f;

        struct QuadComposePSConstants {
            float outerTan[4];
            float innerTan[4];
            float outerUv[4];
            float innerUv[4];
            float rotation[3][4];
            float outline[4];
            float inspect[4];
            float tint[4];
            float outerClamp[4];
            float innerClamp[4];
        };

        // An inner FOV of the given fraction of the outer one, centred on the given direction (angles, radians) and
        // moved as needed to stay inside the outer FOV.
        XrFovf makeInnerFov(const XrFovf& outer, float fraction, float centreX, float centreY) {
            const float halfWidth = fraction * (outer.angleRight - outer.angleLeft) / 2;
            const float halfHeight = fraction * (outer.angleUp - outer.angleDown) / 2;
            centreX = std::clamp(centreX, outer.angleLeft + halfWidth, outer.angleRight - halfWidth);
            centreY = std::clamp(centreY, outer.angleDown + halfHeight, outer.angleUp - halfHeight);

            XrFovf inner;
            inner.angleLeft = centreX - halfWidth;
            inner.angleRight = centreX + halfWidth;
            inner.angleDown = centreY - halfHeight;
            inner.angleUp = centreY + halfHeight;
            return inner;
        }

        void setTangents(float out[4], const XrFovf& fov) {
            out[0] = tan(fov.angleLeft);
            out[1] = tan(fov.angleRight);
            out[2] = tan(fov.angleUp);
            out[3] = tan(fov.angleDown);
        }

        void setUvTransform(float out[4], const XrRect2Di& rect, const ovrTextureSwapChainDesc& desc) {
            out[0] = (float)rect.extent.width / desc.Width;
            out[1] = (float)rect.extent.height / desc.Height;
            out[2] = (float)rect.offset.x / desc.Width;
            out[3] = (float)rect.offset.y / desc.Height;
        }

        // The texture uv range of the rect's texel centres (min.xy, max.zw), to keep bilinear filtering inside it.
        void setUvClamp(float out[4], const XrRect2Di& rect, const ovrTextureSwapChainDesc& desc) {
            out[0] = (rect.offset.x + 0.5f) / desc.Width;
            out[1] = (rect.offset.y + 0.5f) / desc.Height;
            out[2] = (rect.offset.x + rect.extent.width - 0.5f) / desc.Width;
            out[3] = (rect.offset.y + rect.extent.height - 0.5f) / desc.Height;
        }

    } // namespace

    bool OpenXrRuntime::isQuadViewConfiguration(XrViewConfigurationType type) const {
        // PRIMARY_STEREO_WITH_FOVEATED_INSET (OpenXR 1.1) has the same value as PRIMARY_QUAD_VARJO.
        return type == XR_VIEW_CONFIGURATION_TYPE_PRIMARY_QUAD_VARJO && (has_XR_VARJO_quad_views || m_apiMinor >= 1);
    }

    bool OpenXrRuntime::isSupportedViewConfiguration(XrViewConfigurationType type) const {
        return type == XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO || isQuadViewConfiguration(type);
    }

    uint32_t OpenXrRuntime::getViewCount(XrViewConfigurationType type) const {
        return isQuadViewConfiguration(type) ? 4 : xr::StereoView::Count;
    }

    XrFovf OpenXrRuntime::getViewFov(XrViewConfigurationType type,
                                     uint32_t viewIndex,
                                     bool foveated,
                                     const XrVector2f* gazeAngles) const {
        const XrFovf& outer = m_cachedEyeFov[viewIndex % xr::StereoView::Count];
        if (!isQuadViewConfiguration(type) || viewIndex < xr::StereoView::Count) {
            return outer;
        }
        if (!foveated) {
            // Fixed inset, centred straight ahead.
            return makeInnerFov(outer, m_headsetPreset.innerFovFraction, 0.f, 0.f);
        }
        // Foveated inset: centred on the gaze (the same direction for both eyes, ie: gaze at infinity), or straight
        // ahead without a valid gaze. It keeps the foveated size either way, so the recommended resolution still fits.
        // The gaze is in view space; a canted eye's view is turned by its yaw.
        return makeInnerFov(outer,
                            m_headsetPreset.innerFovFractionFoveated,
                            gazeAngles ? gazeAngles->x - getEyeYawAngle(viewIndex % xr::StereoView::Count) : 0.f,
                            gazeAngles ? gazeAngles->y : 0.f);
    }

    float OpenXrRuntime::getEyeYawAngle(uint32_t eye) const {
        // Where the eye's forward (-Z) points, as an angle in view space (to the right is positive, like XrFovf).
        const OVR::Quatf orientation = m_cachedEyeInfo[eye].HmdToEyePose.Orientation;
        const OVR::Vector3f forward = orientation.Rotate(OVR::Vector3f(0, 0, -1));
        return std::atan2(forward.x, -forward.z);
    }

    bool OpenXrRuntime::getFoveatedGaze(XrVector2f& gazeAngles) const {
        if (m_eyeTrackingType != EyeTracking::Emulated) {
            return false;
        }
        return m_emulatedGaze.GetGaze(gazeAngles);
    }

    // Diagnostics: the app gets only an error code for a rejected pose, so say which pose it was (first few only).
    void OpenXrRuntime::logInvalidPose(const char* what, uint32_t index, const XrPosef& pose) const {
        static std::atomic<int> count{0};
        if (count++ < 10) {
            ErrorLog("Invalid pose in xrEndFrame: %s %u, orientation (%f, %f, %f, %f) position (%f, %f, %f)\n",
                     what,
                     index,
                     pose.orientation.x,
                     pose.orientation.y,
                     pose.orientation.z,
                     pose.orientation.w,
                     pose.position.x,
                     pose.position.y,
                     pose.position.z);
            // Seen in testing: OpenXR Toolkit passes only the 2 stereo views on, and the inner views arrive empty.
            if (m_isQuadSession && index >= xr::StereoView::Count && pose.orientation.x == 0 &&
                pose.orientation.y == 0 && pose.orientation.z == 0 && pose.orientation.w == 0) {
                ErrorLog("An inner (focus) view is empty. An API layer that doesn't support quad views may be dropping "
                         "it (OpenXR Toolkit does): disable it, e.g. DISABLE_XR_APILAYER_MBUCCHIA_toolkit=1\n");
            }
        }
    }

    // Diagnostics: log each distinct way the app calls xrLocateViews().
    void OpenXrRuntime::logLocateViewsCall(XrViewConfigurationType type, uint32_t capacity, bool foveated) const {
        static std::mutex mutex;
        static std::set<std::tuple<int, uint32_t, bool>> seen;
        std::unique_lock lock(mutex);
        if (seen.insert({(int)type, capacity, foveated}).second) {
            Log("xrLocateViews: %s, capacity %u%s\n",
                isQuadViewConfiguration(type) ? "quad views" : xr::ToCString(type),
                capacity,
                foveated ? ", foveated" : "");
        }
    }

    float OpenXrRuntime::getViewPixelDensity(XrViewConfigurationType type, uint32_t viewIndex) const {
        if (!isQuadViewConfiguration(type)) {
            return 1.f;
        }
        return viewIndex < xr::StereoView::Count ? m_headsetPreset.outerDensity : m_headsetPreset.innerDensity;
    }

    bool OpenXrRuntime::isFoveatedRenderingActive(const void* next) const {
        if (!has_XR_VARJO_foveated_rendering) {
            return false;
        }
        const XrBaseInStructure* entry = reinterpret_cast<const XrBaseInStructure*>(next);
        while (entry) {
            if (entry->type == XR_TYPE_FOVEATED_VIEW_CONFIGURATION_VIEW_VARJO) {
                return reinterpret_cast<const XrFoveatedViewConfigurationViewVARJO*>(entry)->foveatedRenderingActive;
            }
            if (entry->type == XR_TYPE_VIEW_LOCATE_FOVEATED_RENDERING_VARJO) {
                return reinterpret_cast<const XrViewLocateFoveatedRenderingVARJO*>(entry)->foveatedRenderingActive;
            }
            entry = entry->next;
        }
        return false;
    }

    void OpenXrRuntime::initializeQuadCompositorResources() {
        CHECK_HRCMD(m_ovrSubmissionDevice->CreatePixelShader(
            g_QuadComposePS, sizeof(g_QuadComposePS), nullptr, m_quadComposePS.ReleaseAndGetAddressOf()));
        setDebugName(m_quadComposePS.Get(), "Quad Compose PS");

        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = (UINT)((sizeof(QuadComposePSConstants) + 15) / 16) * 16;
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        desc.Usage = D3D11_USAGE_DYNAMIC;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        CHECK_HRCMD(m_ovrSubmissionDevice->CreateBuffer(&desc, nullptr, m_quadComposeConstants.ReleaseAndGetAddressOf()));
        setDebugName(m_quadComposeConstants.Get(), "Quad Compose Constants");

        // The viewer's inspection overlays (emulator/viewer_window.cpp).
        CHECK_HRCMD(m_ovrSubmissionDevice->CreatePixelShader(
            g_ViewerOverlayPS, sizeof(g_ViewerOverlayPS), nullptr, m_viewerOverlayPS.ReleaseAndGetAddressOf()));
        setDebugName(m_viewerOverlayPS.Get(), "Viewer Overlay PS");
        desc.ByteWidth = 9 * 4 * sizeof(float);
        CHECK_HRCMD(
            m_ovrSubmissionDevice->CreateBuffer(&desc, nullptr, m_viewerOverlayConstants.ReleaseAndGetAddressOf()));
        setDebugName(m_viewerOverlayConstants.Get(), "Viewer Overlay Constants");
        // The viewer's layout and zoom (emulator/viewer_window.cpp).
        CHECK_HRCMD(m_ovrSubmissionDevice->CreatePixelShader(
            g_ViewerBlitPS, sizeof(g_ViewerBlitPS), nullptr, m_viewerBlitPS.ReleaseAndGetAddressOf()));
        setDebugName(m_viewerBlitPS.Get(), "Viewer Blit PS");
        desc.ByteWidth = 7 * 4 * sizeof(float);
        CHECK_HRCMD(
            m_ovrSubmissionDevice->CreateBuffer(&desc, nullptr, m_viewerBlitConstants.ReleaseAndGetAddressOf()));
        setDebugName(m_viewerBlitConstants.Get(), "Viewer Blit Constants");
        D3D11_BLEND_DESC blendDesc{};
        blendDesc.RenderTarget[0].BlendEnable = TRUE;
        blendDesc.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
        blendDesc.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        blendDesc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        blendDesc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        blendDesc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
        blendDesc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        blendDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN |
                                                          D3D11_COLOR_WRITE_ENABLE_BLUE;
        CHECK_HRCMD(m_ovrSubmissionDevice->CreateBlendState(&blendDesc, m_viewerOverlayBlend.ReleaseAndGetAddressOf()));
    }

    void OpenXrRuntime::cleanupQuadCompositorResources() {
        for (auto& info : m_quadInspectInfo) {
            info = {};
        }
        for (auto& output : m_quadCompositeOutput) {
            output.srvs.clear();
            output.rtvs.clear();
            output.images.clear();
            if (output.ovrSwapchain) {
                ovr_DestroyTextureSwapChain(m_ovrSession, output.ovrSwapchain);
                output.ovrSwapchain = nullptr;
            }
        }
        m_quadComposePS.Reset();
        m_quadComposeConstants.Reset();
        m_viewerOverlayPS.Reset();
        m_viewerOverlayConstants.Reset();
        m_viewerOverlayBlend.Reset();
        m_viewerBlitPS.Reset();
        m_viewerBlitConstants.Reset();
        m_hudSRV.Reset();
        m_hudTexture.Reset();
        m_hudVersion = 0;
        m_hudWidth = m_hudHeight = 0;
    }

    void OpenXrRuntime::ensureQuadCompositeOutput(uint32_t eye, const ovrSizei& size, bool isSRGB) {
        auto& output = m_quadCompositeOutput[eye];
        const auto format = isSRGB ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_B8G8R8A8_UNORM;
        if (output.ovrSwapchain) {
            ovrTextureSwapChainDesc desc{};
            CHECK_OVRCMD(ovr_GetTextureSwapChainDesc(m_ovrSession, output.ovrSwapchain, &desc));
            const bool descIsSRGB = desc.Format == OVR_FORMAT_B8G8R8A8_UNORM_SRGB;
            if (desc.Width == size.w && desc.Height == size.h && descIsSRGB == isSRGB) {
                return;
            }
            m_quadInspectInfo[eye] = {};
            output.srvs.clear();
            output.rtvs.clear();
            output.images.clear();
            ovr_DestroyTextureSwapChain(m_ovrSession, output.ovrSwapchain);
            output.ovrSwapchain = nullptr;
        }

        ovrTextureSwapChainDesc desc{};
        desc.Type = ovrTexture_2D;
        desc.ArraySize = 1;
        desc.Width = size.w;
        desc.Height = size.h;
        desc.MipLevels = 1;
        desc.SampleCount = 1;
        desc.Format = isSRGB ? OVR_FORMAT_B8G8R8A8_UNORM_SRGB : OVR_FORMAT_B8G8R8A8_UNORM;
        desc.BindFlags = ovrTextureBind_DX_RenderTarget;
        desc.MiscFlags = ovrTextureMisc_DX_Typeless;
        CHECK_OVRCMD(
            ovr_CreateTextureSwapChainDX(m_ovrSession, m_ovrSubmissionDevice.Get(), &desc, &output.ovrSwapchain));

        int count = -1;
        CHECK_OVRCMD(ovr_GetTextureSwapChainLength(m_ovrSession, output.ovrSwapchain, &count));
        for (int i = 0; i < count; i++) {
            ComPtr<ID3D11Texture2D> texture;
            CHECK_OVRCMD(ovr_GetTextureSwapChainBufferDX(
                m_ovrSession, output.ovrSwapchain, i, IID_PPV_ARGS(texture.ReleaseAndGetAddressOf())));
            setDebugName(texture.Get(), fmt::format("Quad Composite Texture[{}, {}]", eye, i));

            D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
            rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            rtvDesc.Format = format;
            ComPtr<ID3D11RenderTargetView> rtv;
            CHECK_HRCMD(m_ovrSubmissionDevice->CreateRenderTargetView(texture.Get(), &rtvDesc, rtv.ReleaseAndGetAddressOf()));
            setDebugName(rtv.Get(), fmt::format("Quad Composite RTV[{}, {}]", eye, i));

            output.images.push_back(std::move(texture));
            output.rtvs.push_back(std::move(rtv));
        }

        Log("Quad views: composited image for eye %u is %dx%d%s\n", eye, size.w, size.h, isSRGB ? " (sRGB)" : "");
    }

    ID3D11ShaderResourceView* OpenXrRuntime::getQuadViewSRV(Swapchain& xrSwapchain, uint32_t slice) {
        auto& resolved = xrSwapchain.resolvedSlices[slice];
        const int index = resolved.lastCommittedIndex;
        if (index < 0 || index >= (int)resolved.images.size()) {
            return nullptr;
        }
        if ((int)resolved.srvs.size() <= index) {
            resolved.srvs.resize(index + 1);
        }
        if (!resolved.srvs[index]) {
            D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
            desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            desc.Format = getShaderResourceViewFormat(xrSwapchain.dxgiFormatForSubmission);
            desc.Texture2D.MipLevels = 1;
            CHECK_HRCMD(m_ovrSubmissionDevice->CreateShaderResourceView(
                resolved.images[index].Get(), &desc, resolved.srvs[index].ReleaseAndGetAddressOf()));
            setDebugName(resolved.srvs[index].Get(),
                         fmt::format("Quad View SRV[{}, {}, {}]", slice, index, (void*)&xrSwapchain));
        }
        return resolved.srvs[index].Get();
    }

    // Called by handleProjectionLayer() for a quad views session, after it handled the outer views 0/1 (validation,
    // resolve, layer pose and FOV). Validates and resolves the inner views 2/3, then replaces each eye's image in the
    // layer with the composited one.
    XrResult OpenXrRuntime::compositeQuadViews(const XrCompositionLayerProjection& proj, ovrLayerEyeFov& layer) {
        for (uint32_t viewIndex = xr::StereoView::Count; viewIndex < 4; viewIndex++) {
            const XrCompositionLayerProjectionView& view = proj.views[viewIndex];
            TraceLoggingWrite(g_traceProvider,
                              "xrEndFrame_View",
                              TLArg("Proj", "Type"),
                              TLArg(viewIndex, "ViewIndex"),
                              TLXArg(view.subImage.swapchain, "Swapchain"),
                              TLArg(view.subImage.imageArrayIndex, "ImageArrayIndex"),
                              TLArg(xr::ToString(view.subImage.imageRect).c_str(), "ImageRect"),
                              TLArg(xr::ToString(view.pose).c_str(), "Pose"),
                              TLArg(xr::ToString(view.fov).c_str(), "Fov"));

            if (!Quaternion::IsNormalized(view.pose.orientation)) {
                logInvalidPose("projection view", viewIndex, view.pose);
                return XR_ERROR_POSE_INVALID;
            }
            if (!m_swapchains.count(view.subImage.swapchain)) {
                return XR_ERROR_HANDLE_INVALID;
            }
            Swapchain& xrSwapchain = *(Swapchain*)view.subImage.swapchain;
            if (xrSwapchain.lastReleasedIndex == -1) {
                return XR_ERROR_LAYER_INVALID;
            }
            if (view.subImage.imageArrayIndex >= xrSwapchain.xrDesc.arraySize || xrSwapchain.xrDesc.faceCount != 1) {
                return XR_ERROR_VALIDATION_FAILURE;
            }
            if (!isValidSwapchainRect(xrSwapchain.ovrDesc, view.subImage.imageRect)) {
                return XR_ERROR_SWAPCHAIN_RECT_INVALID;
            }

            // We only read the image, so it never needs to be committed to OVR.
            resolveSwapchainImage(xrSwapchain,
                                  view.subImage.imageArrayIndex,
                                  m_precompositor.resolvedSwapchainImages,
                                  true /* skipCommit */);
            preprocessSwapchainImage(xrSwapchain,
                                     m_precompositor.layerIndex,
                                     view.subImage.imageArrayIndex,
                                     proj.layerFlags,
                                     view.subImage.imageRect);
        }

        // Log how the app lays out its views (swapchains, array slices, rects) when it changes, for the first changes
        // only (a dynamic resolution would change it every frame).
        {
            static std::string lastLayout;
            static uint32_t layoutLogs = 0;
            std::string layout;
            for (uint32_t viewIndex = 0; viewIndex < 4; viewIndex++) {
                const XrSwapchainSubImage& subImage = proj.views[viewIndex].subImage;
                const Swapchain& swapchain = *(Swapchain*)subImage.swapchain;
                layout += fmt::format("{}view {}: swapchain {} {}x{}x{} slice {} rect {}",
                                      viewIndex ? "; " : "",
                                      viewIndex,
                                      (void*)subImage.swapchain,
                                      swapchain.ovrDesc.Width,
                                      swapchain.ovrDesc.Height,
                                      swapchain.xrDesc.arraySize,
                                      subImage.imageArrayIndex,
                                      xr::ToString(subImage.imageRect));
            }
            if (layout != lastLayout && layoutLogs < 10) {
                Log("Quad views layout: %s\n", layout.c_str());
                lastLayout = layout;
                layoutLogs++;
            }
        }

        // We are about to do something destructive to the application context. Save the context. It will be restored
        // at the end of xrEndFrame().
        if (m_d3d11Device == m_ovrSubmissionDevice && !m_d3d11ContextState) {
            m_ovrSubmissionContext->SwapDeviceContextState(m_ovrSubmissionContextState.Get(),
                                                           m_d3d11ContextState.ReleaseAndGetAddressOf());
        }

        auto* const context = m_ovrSubmissionContext.Get();
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        context->IASetInputLayout(nullptr);
        context->VSSetShader(m_fullQuadVS.Get(), nullptr, 0);
        context->PSSetShader(m_quadComposePS.Get(), nullptr, 0);
        context->RSSetState(nullptr);
        context->OMSetBlendState(nullptr, nullptr, 0xffffffff);
        context->OMSetDepthStencilState(nullptr, 0);
        context->PSSetSamplers(0, 1, m_linearClampSampler.GetAddressOf());

        const bool outline = m_headInput.IsInsetOutlineEnabled();

        // Inspection (emulator/inspection.h). Flicker shows the outer view alone for the second half of each cycle.
        const phantomhmd::InspectionConfig inspection = m_inspection.GetConfig();
        uint32_t inspectMode = 0;
        switch (inspection.insetView) {
        case phantomhmd::InsetView::Tint:
            inspectMode = 1;
            break;
        case phantomhmd::InsetView::Flicker: {
            LARGE_INTEGER now{}, frequency{};
            QueryPerformanceCounter(&now);
            QueryPerformanceFrequency(&frequency);
            const double cycles = (double)now.QuadPart / frequency.QuadPart * inspection.flickerHz;
            inspectMode = cycles - std::floor(cycles) >= 0.5 ? 2 : 0;
            break;
        }
        case phantomhmd::InsetView::Difference:
            inspectMode = 3;
            break;
        default:
            break;
        }

        for (uint32_t eye = 0; eye < xr::StereoView::Count; eye++) {
            const XrCompositionLayerProjectionView& outerView = proj.views[eye];
            const XrCompositionLayerProjectionView& innerView = proj.views[eye + xr::StereoView::Count];
            Swapchain& outerSwapchain = *(Swapchain*)outerView.subImage.swapchain;
            Swapchain& innerSwapchain = *(Swapchain*)innerView.subImage.swapchain;

            ID3D11ShaderResourceView* const srvs[] = {
                getQuadViewSRV(outerSwapchain, outerView.subImage.imageArrayIndex),
                getQuadViewSRV(innerSwapchain, innerView.subImage.imageArrayIndex)};
            if (!srvs[0] || !srvs[1]) {
                continue;
            }

            // Keep the inner view's pixel density across the whole composited image.
            const XrRect2Di& outerRect = outerView.subImage.imageRect;
            const XrRect2Di& innerRect = innerView.subImage.imageRect;
            const float outerTanWidth = tan(outerView.fov.angleRight) - tan(outerView.fov.angleLeft);
            // The inner view's density where it is centred: its tangent width changes as the inset follows the gaze,
            // its angular width doesn't, so the composited image keeps its size (and swapchain) while the gaze moves.
            const float innerTanWidth = 2 * tan((innerView.fov.angleRight - innerView.fov.angleLeft) / 2);
            float scale = 1.f;
            if (outerTanWidth > 0 && innerTanWidth > 0 && outerRect.extent.width > 0) {
                scale = (innerRect.extent.width / innerTanWidth) / (outerRect.extent.width / outerTanWidth);
            }
            scale = std::clamp(scale, 1.f, k_maxCompositeScale);
            ovrSizei size;
            size.w = (int)std::min((uint32_t)(outerRect.extent.width * scale + 0.5f), k_maxCompositeSize);
            size.h = (int)std::min((uint32_t)(outerRect.extent.height * scale + 0.5f), k_maxCompositeSize);

            // sRGB and float sources hold linear values: write them through an sRGB target. Other UNORM sources are
            // passed through as they are, as OVR would show them.
            const DXGI_FORMAT sourceFormat = outerSwapchain.dxgiFormatForSubmission;
            const bool isSRGB = isSRGBFormat(sourceFormat) || sourceFormat == DXGI_FORMAT_R16G16B16A16_FLOAT ||
                                sourceFormat == DXGI_FORMAT_R11G11B10_FLOAT ||
                                sourceFormat == DXGI_FORMAT_R32G32B32A32_FLOAT;
            ensureQuadCompositeOutput(eye, size, isSRGB);
            auto& output = m_quadCompositeOutput[eye];

            int imageIndex = 0;
            CHECK_OVRCMD(ovr_GetTextureSwapChainCurrentIndex(m_ovrSession, output.ovrSwapchain, &imageIndex));

            {
                QuadComposePSConstants constants{};
                setTangents(constants.outerTan, outerView.fov);
                setTangents(constants.innerTan, innerView.fov);
                setUvTransform(constants.outerUv, outerRect, outerSwapchain.ovrDesc);
                setUvTransform(constants.innerUv, innerRect, innerSwapchain.ovrDesc);
                setUvClamp(constants.outerClamp, outerRect, outerSwapchain.ovrDesc);
                setUvClamp(constants.innerClamp, innerRect, innerSwapchain.ovrDesc);

                // Outer view space -> inner view space. The positions are the same eye, so only the rotation counts.
                const auto outerOrientation = LoadXrQuaternion(outerView.pose.orientation);
                const auto innerOrientation = LoadXrQuaternion(innerView.pose.orientation);
                const auto relative =
                    DirectX::XMQuaternionMultiply(outerOrientation, DirectX::XMQuaternionInverse(innerOrientation));
                const DirectX::XMVECTOR basis[3] = {DirectX::XMVectorSet(1, 0, 0, 0),
                                                    DirectX::XMVectorSet(0, 1, 0, 0),
                                                    DirectX::XMVectorSet(0, 0, 1, 0)};
                for (uint32_t column = 0; column < 3; column++) {
                    DirectX::XMFLOAT3 rotated;
                    DirectX::XMStoreFloat3(&rotated, DirectX::XMVector3Rotate(basis[column], relative));
                    constants.rotation[0][column] = rotated.x;
                    constants.rotation[1][column] = rotated.y;
                    constants.rotation[2][column] = rotated.z;
                }

                if (outline) {
                    constants.outline[0] = k_outlineColor[0];
                    constants.outline[1] = k_outlineColor[1];
                    constants.outline[2] = k_outlineColor[2];
                    constants.outline[3] = k_outlineWidth;
                }

                constants.inspect[0] = (float)inspectMode;
                constants.inspect[1] = inspection.diffGain;
                constants.inspect[2] = k_tintStrength;
                constants.tint[0] = k_tintColor[0];
                constants.tint[1] = k_tintColor[1];
                constants.tint[2] = k_tintColor[2];

                D3D11_MAPPED_SUBRESOURCE mapped;
                CHECK_HRCMD(context->Map(m_quadComposeConstants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
                memcpy(mapped.pData, &constants, sizeof(constants));
                context->Unmap(m_quadComposeConstants.Get(), 0);
                context->PSSetConstantBuffers(0, 1, m_quadComposeConstants.GetAddressOf());
            }

            context->OMSetRenderTargets(1, output.rtvs[imageIndex].GetAddressOf(), nullptr);
            D3D11_VIEWPORT viewport{};
            viewport.Width = (float)size.w;
            viewport.Height = (float)size.h;
            viewport.MaxDepth = 1.f;
            context->RSSetViewports(1, &viewport);
            context->PSSetShaderResources(0, 2, srvs);
            context->Draw(3, 0);

            ID3D11ShaderResourceView* const nullSRVs[] = {nullptr, nullptr};
            context->PSSetShaderResources(0, 2, nullSRVs);
            context->OMSetRenderTargets(0, nullptr, nullptr);

            CHECK_OVRCMD(ovr_CommitTextureSwapChain(m_ovrSession, output.ovrSwapchain));

            // For the viewer's magnifier (viewer_window.cpp).
            {
                if (output.srvs.size() < output.images.size()) {
                    output.srvs.resize(output.images.size());
                }
                if (!output.srvs[imageIndex]) {
                    // Raw values (sRGB-encoded when the image is sRGB), as the viewer's swapchain takes them.
                    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
                    srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
                    srvDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                    srvDesc.Texture2D.MipLevels = 1;
                    CHECK_HRCMD(m_ovrSubmissionDevice->CreateShaderResourceView(
                        output.images[imageIndex].Get(), &srvDesc, output.srvs[imageIndex].ReleaseAndGetAddressOf()));
                    setDebugName(output.srvs[imageIndex].Get(),
                                 fmt::format("Quad Composite SRV[{}, {}]", eye, imageIndex));
                }
                auto& info = m_quadInspectInfo[eye];
                info.srv = output.srvs[imageIndex];
                info.size = size;
                info.outerFov = outerView.fov;
                info.innerFov = innerView.fov;
                info.valid = true;
            }

            // The composited image covers the outer view's FOV from the outer view's pose, which the layer already has.
            layer.ColorTexture[eye] = output.ovrSwapchain;
            layer.Viewport[eye].Pos = {0, 0};
            layer.Viewport[eye].Size = size;
        }

        // Unbind all resources to avoid D3D validation errors.
        {
            context->VSSetShader(nullptr, nullptr, 0);
            context->PSSetShader(nullptr, nullptr, 0);
            ID3D11Buffer* nullCBV[] = {nullptr};
            context->PSSetConstantBuffers(0, 1, nullCBV);
            ID3D11SamplerState* nullSampler[] = {nullptr};
            context->PSSetSamplers(0, 1, nullSampler);
        }

        return XR_SUCCESS;
    }

} // namespace virtualdesktop_openxr

#endif
