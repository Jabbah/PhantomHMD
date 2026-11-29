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

// The runtime's side of the performance HUD and the capture (emulator/frame_stats.h, perf_hud.h, capture.h): what
// the frame loop records, the HUD's text, and a capture's images and metadata.

#include "pch.h"

#ifdef PHANTOM_HMD

#include <psapi.h>

#include "log.h"
#include "runtime.h"
#include "utils.h"
#include "version.h"

namespace virtualdesktop_openxr {

    using namespace virtualdesktop_openxr::log;
    using namespace virtualdesktop_openxr::utils;

    namespace {

        // API layer warnings show this long after the session starts while the HUD is off (always while it is on).
        constexpr ULONGLONG k_layerWarningMs = 20000;

        ULONGLONG g_layerWarningUntil = 0;

        float degrees(float radians) {
            return radians * 180.f / (float)M_PI;
        }

        cJSON* makeFov(const XrFovf& fov) {
            cJSON* object = cJSON_CreateObject();
            cJSON_AddNumberToObject(object, "left", degrees(fov.angleLeft));
            cJSON_AddNumberToObject(object, "right", degrees(fov.angleRight));
            cJSON_AddNumberToObject(object, "up", degrees(fov.angleUp));
            cJSON_AddNumberToObject(object, "down", degrees(fov.angleDown));
            return object;
        }

        cJSON* makePose(const XrQuaternionf& orientation, const XrVector3f& position) {
            cJSON* object = cJSON_CreateObject();
            const float q[] = {orientation.x, orientation.y, orientation.z, orientation.w};
            const float p[] = {position.x, position.y, position.z};
            cJSON_AddItemToObject(object, "orientation", cJSON_CreateFloatArray(q, 4));
            cJSON_AddItemToObject(object, "position", cJSON_CreateFloatArray(p, 3));
            return object;
        }

        cJSON* makePose(const XrPosef& pose) {
            return makePose(pose.orientation, pose.position);
        }

        cJSON* makeRect(const XrRect2Di& rect) {
            cJSON* object = cJSON_CreateObject();
            cJSON_AddNumberToObject(object, "x", rect.offset.x);
            cJSON_AddNumberToObject(object, "y", rect.offset.y);
            cJSON_AddNumberToObject(object, "width", rect.extent.width);
            cJSON_AddNumberToObject(object, "height", rect.extent.height);
            return object;
        }

        cJSON* makeGaze(bool valid, const XrVector2f& angles) {
            cJSON* object = cJSON_CreateObject();
            cJSON_AddBoolToObject(object, "valid", valid);
            cJSON_AddNumberToObject(object, "xDegrees", degrees(angles.x));
            cJSON_AddNumberToObject(object, "yDegrees", degrees(angles.y));
            return object;
        }

        std::string formatMs(float ms) {
            return ms >= 0 ? fmt::format("{:.2f} ms", ms) : std::string("n/a");
        }

        std::string localTime(const char* format) {
            const std::time_t now = std::time(nullptr);
            std::tm local{};
            localtime_s(&local, &now);
            char text[64]{};
            std::strftime(text, sizeof(text), format, &local);
            return text;
        }

        // The quad views composite's scale, as compositeQuadViews() works it out (without its limits): the inner
        // view's pixel density over the outer view's.
        float getInnerToOuterDensity(const XrCompositionLayerProjectionView& outer,
                                     const XrCompositionLayerProjectionView& inner) {
            const float outerTanWidth = tan(outer.fov.angleRight) - tan(outer.fov.angleLeft);
            const float innerTanWidth = 2 * tan((inner.fov.angleRight - inner.fov.angleLeft) / 2);
            if (outerTanWidth <= 0 || innerTanWidth <= 0 || outer.subImage.imageRect.extent.width <= 0) {
                return 1.f;
            }
            return std::max(1.f,
                            (inner.subImage.imageRect.extent.width / innerTanWidth) /
                                (outer.subImage.imageRect.extent.width / outerTanWidth));
        }

    } // namespace

    // Called when the session is created: the API layers are loaded by then.
    namespace {
        constexpr uint32_t k_maxLayerStructureLogs = 40;

        std::string describePose(const XrPosef& pose) {
            return fmt::format("pos ({:.2f}, {:.2f}, {:.2f}) rot ({:.3f}, {:.3f}, {:.3f}, {:.3f})",
                               pose.position.x,
                               pose.position.y,
                               pose.position.z,
                               pose.orientation.x,
                               pose.orientation.y,
                               pose.orientation.z,
                               pose.orientation.w);
        }
    } // namespace

    // The structure leaves out poses (a world-locked menu may move every frame); the logged lines include them.
    void OpenXrRuntime::logLayerStructure(const XrFrameEndInfo& frameEndInfo) {
        if (m_layerStructureLogs > k_maxLayerStructureLogs) {
            return;
        }

        std::shared_lock lock(m_actionsAndSpacesMutex);
        const auto describeSpace = [this](XrSpace space) -> std::string {
            if (!m_spaces.count(space)) {
                return "invalid space";
            }
            const auto& xrSpace = *(const Space*)space;
            if (xrSpace.action != XR_NULL_HANDLE) {
                return "action space";
            }
            switch (xrSpace.referenceType) {
            case XR_REFERENCE_SPACE_TYPE_VIEW:
                return "VIEW";
            case XR_REFERENCE_SPACE_TYPE_LOCAL:
                return "LOCAL";
            case XR_REFERENCE_SPACE_TYPE_STAGE:
                return "STAGE";
            default:
                return fmt::format("space type {}", (int)xrSpace.referenceType);
            }
        };

        const auto describeSubImage = [this](const XrSwapchainSubImage& subImage) -> std::string {
            if (!m_swapchains.count(subImage.swapchain)) {
                return "invalid swapchain";
            }
            const auto& xrSwapchain = *(const Swapchain*)subImage.swapchain;
            return fmt::format("swapchain {}x{}{}{} rect {},{} {}x{}",
                               xrSwapchain.xrDesc.width,
                               xrSwapchain.xrDesc.height,
                               xrSwapchain.xrDesc.arraySize > 1 ? fmt::format(" slice {}", subImage.imageArrayIndex)
                                                                : std::string(),
                               (xrSwapchain.xrDesc.createFlags & XR_SWAPCHAIN_CREATE_STATIC_IMAGE_BIT) ? " static"
                                                                                                        : "",
                               subImage.imageRect.offset.x,
                               subImage.imageRect.offset.y,
                               subImage.imageRect.extent.width,
                               subImage.imageRect.extent.height);
        };

        std::string structure = fmt::format("{} layer(s), blend mode {}", frameEndInfo.layerCount, (int)frameEndInfo.environmentBlendMode);
        std::vector<std::string> lines;
        for (uint32_t i = 0; i < frameEndInfo.layerCount; i++) {
            const XrCompositionLayerBaseHeader* header = frameEndInfo.layers[i];
            if (!header) {
                structure += " | null";
                lines.push_back("null layer");
                continue;
            }
            std::string what;
            std::string pose;
            const std::string space = describeSpace(header->space);
            if (header->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION) {
                const auto& proj = *reinterpret_cast<const XrCompositionLayerProjection*>(header);
                what = fmt::format("projection in {}, {} view(s)", space, proj.viewCount);
                for (uint32_t v = 0; v < proj.viewCount && v < 4; v++) {
                    what += fmt::format("; view {}: {}", v, describeSubImage(proj.views[v].subImage));
                }
            } else if (header->type == XR_TYPE_COMPOSITION_LAYER_QUAD) {
                const auto& quad = *reinterpret_cast<const XrCompositionLayerQuad*>(header);
                what = fmt::format("quad in {}, {:.2f} x {:.2f} m, eye visibility {}, {}",
                                   space,
                                   quad.size.width,
                                   quad.size.height,
                                   (int)quad.eyeVisibility,
                                   describeSubImage(quad.subImage));
                pose = describePose(quad.pose);
            } else if (header->type == XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR) {
                const auto& cylinder = *reinterpret_cast<const XrCompositionLayerCylinderKHR*>(header);
                what = fmt::format("cylinder in {}, radius {:.2f} m, angle {:.1f} deg, aspect {:.3f}, eye visibility {}, {}",
                                   space,
                                   cylinder.radius,
                                   cylinder.centralAngle * 180.f / 3.14159265f,
                                   cylinder.aspectRatio,
                                   (int)cylinder.eyeVisibility,
                                   describeSubImage(cylinder.subImage));
                pose = describePose(cylinder.pose);
            } else if (header->type == XR_TYPE_COMPOSITION_LAYER_CUBE_KHR) {
                what = fmt::format("cube in {}", space);
            } else {
                what = fmt::format("layer type {} in {}", (int)header->type, space);
            }
            what += fmt::format(", flags 0x{:x}", header->layerFlags);
            structure += " | " + what;
            lines.push_back(pose.empty() ? what : what + ", " + pose);
        }

        if (structure == m_lastLayerStructure) {
            return;
        }
        m_lastLayerStructure = structure;
        if (m_layerStructureLogs++ == k_maxLayerStructureLogs) {
            Log("Composition layers: further changes are not logged this session\n");
            return;
        }
        Log("Composition layers: %u (blend mode %d)\n", frameEndInfo.layerCount, (int)frameEndInfo.environmentBlendMode);
        for (size_t i = 0; i < lines.size(); i++) {
            Log("  layer %zu: %s\n", i, lines[i].c_str());
        }
    }

    void OpenXrRuntime::detectApiLayers() {
        m_apiLayers.clear();
        m_apiLayerWarning.clear();

        // Every OpenXR API layer exports the loader's negotiation function.
        std::vector<HMODULE> modules(1024);
        DWORD needed = 0;
        if (K32EnumProcessModules(GetCurrentProcess(), modules.data(), (DWORD)(modules.size() * sizeof(HMODULE)), &needed)) {
            modules.resize(std::min<size_t>(modules.size(), needed / sizeof(HMODULE)));
            for (HMODULE module : modules) {
                if (!GetProcAddress(module, "xrNegotiateLoaderApiLayerInterface")) {
                    continue;
                }
                wchar_t path[MAX_PATH]{};
                GetModuleFileNameW(module, path, (DWORD)std::size(path));
                std::string name = xr::wide_to_utf8(std::filesystem::path(path).stem().wstring());

                std::string lower = name;
                std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return (char)std::tolower(c); });
                if (lower.find("toolkit") != std::string::npos) {
                    // The companion app's per-app "disable" keeps the layer loaded but passes everything through:
                    // HKCU\SOFTWARE\OpenXR_Toolkit\<application name>, bypass = 1.
                    if (utils::RegGetDword(HKEY_CURRENT_USER, "SOFTWARE\\OpenXR_Toolkit\\" + m_applicationName, "bypass")
                            .value_or(0)) {
                        name += " (bypassed)";
                    } else {
                        m_apiLayerWarning =
                            "OpenXR Toolkit is loaded: it breaks quad views (disable it for quad views testing)";
                    }
                } else if (lower.find("quad_views") != std::string::npos || lower.find("quadviews") != std::string::npos) {
                    m_apiLayerWarning = "The Quad-Views-Foveated layer is loaded: it intercepts the quad views extensions";
                }
                m_apiLayers.push_back(name);
            }
        }

        std::string list;
        for (const auto& name : m_apiLayers) {
            list += (list.empty() ? "" : ", ") + name;
        }
        Log("OpenXR API layers loaded: %s\n", list.empty() ? "none" : list.c_str());
        if (!m_apiLayerWarning.empty()) {
            Log("Warning: %s\n", m_apiLayerWarning.c_str());
        }
        g_layerWarningUntil = GetTickCount64() + k_layerWarningMs;
    }

    // Called by handleProjectionLayer() for the frame's first projection layer, after its views were resolved (and
    // for quad views, composited).
    void OpenXrRuntime::onProjectionLayerSubmitted(const XrCompositionLayerProjection& proj) {
        const uint32_t viewCount = m_isQuadSession ? 4u : (uint32_t)xr::StereoView::Count;

        uint64_t pixels = 0;
        for (uint32_t i = 0; i < viewCount; i++) {
            const XrExtent2Di& extent = proj.views[i].subImage.imageRect.extent;
            pixels += (uint64_t)extent.width * extent.height;
        }
        uint64_t stereoEquivalent = pixels;
        if (m_isQuadSession) {
            // Stereo views covering the outer FOV at the inner views' density.
            stereoEquivalent = 0;
            for (uint32_t eye = 0; eye < xr::StereoView::Count; eye++) {
                const auto& outer = proj.views[eye];
                const float scale = getInnerToOuterDensity(outer, proj.views[eye + xr::StereoView::Count]);
                stereoEquivalent += (uint64_t)((double)outer.subImage.imageRect.extent.width * scale *
                                               outer.subImage.imageRect.extent.height * scale);
            }
        }
        m_frameStats.SetPixels(viewCount, pixels, stereoEquivalent);

        if (!m_captureThisFrame || !m_capture.IsCollecting() || !m_capturedViews.empty()) {
            return;
        }

        XrPosef layerPose = xr::math::Pose::Identity();
        locateSpace(*(Space*)proj.space, *m_originSpace, m_precompositor.displayTime, layerPose);
        m_capturedLayerSpace = proj.space;
        m_capturedDisplayTime = m_precompositor.displayTime;

        static const char* const quadRoles[] = {"outer-left", "outer-right", "inner-left", "inner-right"};
        static const char* const stereoRoles[] = {"left", "right"};
        for (uint32_t i = 0; i < viewCount; i++) {
            const XrCompositionLayerProjectionView& view = proj.views[i];
            Swapchain& swapchain = *(Swapchain*)view.subImage.swapchain;
            std::string file;
            if (view.subImage.imageArrayIndex < swapchain.resolvedSlices.size()) {
                const SwapchainSlice& slice = swapchain.resolvedSlices[view.subImage.imageArrayIndex];
                const int index = slice.lastCommittedIndex;
                if (index >= 0 && index < (int)slice.images.size()) {
                    const XrRect2Di& rect = view.subImage.imageRect;
                    D3D11_BOX box{(UINT)rect.offset.x,
                                  (UINT)rect.offset.y,
                                  0,
                                  (UINT)(rect.offset.x + rect.extent.width),
                                  (UINT)(rect.offset.y + rect.extent.height),
                                  1};
                    file = m_capture.AddImage(m_ovrSubmissionDevice.Get(),
                                              m_ovrSubmissionContext.Get(),
                                              fmt::format("view{}-{}", i, m_isQuadSession ? quadRoles[i] : stereoRoles[i]),
                                              slice.images[index].Get(),
                                              0,
                                              box,
                                              swapchain.dxgiFormatForSubmission);
                }
            }
            m_capturedViews.push_back({i, view, xr::math::Pose::Multiply(view.pose, layerPose), &swapchain, file});
        }

        if (m_isQuadSession) {
            static const char* const eyes[] = {"left", "right"};
            for (uint32_t eye = 0; eye < xr::StereoView::Count; eye++) {
                const QuadInspectInfo& info = m_quadInspectInfo[eye];
                if (!info.valid || !info.srv) {
                    continue;
                }
                ComPtr<ID3D11Resource> resource;
                info.srv->GetResource(resource.GetAddressOf());
                ComPtr<ID3D11Texture2D> texture;
                if (FAILED(resource.As(&texture))) {
                    continue;
                }
                D3D11_TEXTURE2D_DESC desc;
                texture->GetDesc(&desc);
                const D3D11_BOX box{0, 0, 0, (UINT)info.size.w, (UINT)info.size.h, 1};
                m_capturedComposite[eye] = m_capture.AddImage(m_ovrSubmissionDevice.Get(),
                                                              m_ovrSubmissionContext.Get(),
                                                              fmt::format("composite-{}", eyes[eye]),
                                                              texture.Get(),
                                                              0,
                                                              box,
                                                              desc.Format);
            }
        }
    }

    // Called by updateMirrorWindow() after the overlays were drawn.
    void OpenXrRuntime::captureViewerImage(ID3D11Texture2D* backBuffer, UINT width, UINT height) {
        if (!m_capture.IsCollecting()) {
            return;
        }
        const D3D11_BOX box{0, 0, 0, width, height, 1};
        m_capturedViewer = m_capture.AddImage(m_ovrSubmissionDevice.Get(),
                                              m_ovrSubmissionContext.Get(),
                                              "viewer",
                                              backBuffer,
                                              0,
                                              box,
                                              DXGI_FORMAT_R8G8B8A8_UNORM);
    }

    // Called at the end of xrEndFrame() in the frame a capture was taken.
    void OpenXrRuntime::finishCapture() {
        if (!m_capture.IsCollecting()) {
            return;
        }
        const std::string folderName = localTime("%Y-%m-%d_%H-%M-%S_") + m_applicationName;
        m_capture.EndFrame(folderName,
                           buildCaptureMetadata(),
                           m_frameStats.FormatCsv(m_capture.GetConfig().frameTimingSeconds));
        Log("Capture taken (%zu views)\n", m_capturedViews.size());
    }

    std::string OpenXrRuntime::buildCaptureMetadata() {
        cJSON* root = cJSON_CreateObject();

        cJSON* emulator = cJSON_AddObjectToObject(root, "emulator");
        cJSON_AddStringToObject(emulator, "name", RUNTIME_PRETTY_NAME);
        cJSON_AddStringToObject(
            emulator,
            "version",
            fmt::format("{}.{}.{}", RuntimeVersionMajor, RuntimeVersionMinor, RuntimeVersionPatch).c_str());
        cJSON_AddStringToObject(root, "time", localTime("%Y-%m-%dT%H:%M:%S").c_str());

        cJSON* application = cJSON_AddObjectToObject(root, "application");
        cJSON_AddStringToObject(application, "name", m_applicationName.c_str());
        cJSON_AddNumberToObject(application, "version", m_applicationVersion);
        cJSON_AddStringToObject(application, "engine", m_engineName.c_str());
        cJSON_AddNumberToObject(application, "engineVersion", m_engineVersion);
        cJSON_AddStringToObject(application, "executable", m_exeName.c_str());
        cJSON* layers = cJSON_AddArrayToObject(application, "apiLayers");
        for (const auto& name : m_apiLayers) {
            cJSON_AddItemToArray(layers, cJSON_CreateString(name.c_str()));
        }

        cJSON* session = cJSON_AddObjectToObject(root, "session");
        cJSON_AddStringToObject(session, "views", m_isQuadSession ? "quad" : "stereo");
        cJSON_AddNumberToObject(session, "frame", (double)m_sessionTotalFrameCount);
        cJSON_AddNumberToObject(session, "displayTime", (double)m_capturedDisplayTime);
        cJSON_AddNumberToObject(session, "refreshRate", m_displayRefreshRate);
        cJSON* eyeFov = cJSON_AddArrayToObject(session, "eyeFovDegrees");
        for (uint32_t eye = 0; eye < xr::StereoView::Count; eye++) {
            cJSON_AddItemToArray(eyeFov, makeFov(m_cachedEyeFov[eye]));
        }

        // The head pose the emulator gives now (the views below have the pose the app rendered with).
        if (m_headInput.IsRunning()) {
            const ovrPosef head = m_headInput.GetPose();
            cJSON_AddItemToObject(root,
                                  "headPose",
                                  makePose(XrQuaternionf{head.Orientation.x, head.Orientation.y, head.Orientation.z,
                                                         head.Orientation.w},
                                           XrVector3f{head.Position.x, head.Position.y, head.Position.z}));
        }

        if (m_emulatedGaze.IsRunning()) {
            cJSON* gaze = cJSON_AddObjectToObject(root, "gaze");
            XrVector2f raw{}, angles{};
            const bool rawValid = m_emulatedGaze.GetRawGaze(raw);
            cJSON_AddItemToObject(gaze, "raw", makeGaze(rawValid, raw));
            double age = 0;
            const bool valid = m_emulatedGaze.GetGaze(angles, &age);
            cJSON* pipeline = makeGaze(valid, angles);
            cJSON_AddNumberToObject(pipeline, "ageMs", age * 1e3);
            cJSON_AddItemToObject(gaze, "pipeline", pipeline);
            cJSON_AddStringToObject(gaze, "status", m_emulatedGaze.GetStatus().c_str());
            const phantomhmd::GazeConfig config = m_emulatedGaze.GetConfig();
            static const char* const sources[] = {"cursor", "random saccades", "saccade pattern", "script"};
            cJSON_AddStringToObject(gaze, "source", config.source < std::size(sources) ? sources[config.source] : "?");
            cJSON_AddNumberToObject(gaze, "rateHz", config.rate);
            cJSON_AddNumberToObject(gaze, "latencyMs", config.latencyMs);
            cJSON_AddNumberToObject(gaze, "noiseDegrees", config.noiseDegrees);
            cJSON_AddNumberToObject(gaze, "dropoutsPerMinute", config.dropoutRatePerMinute);
            cJSON_AddNumberToObject(gaze, "dropoutDurationMs", config.dropoutDurationMs);
            cJSON_AddBoolToObject(gaze, "lost", config.manualLoss);
            cJSON_AddBoolToObject(gaze, "centreLock", config.centreLock);
            cJSON_AddNumberToObject(gaze, "seed", config.seed);
            if (config.source == 3) {
                const phantomhmd::GazeScriptStatus status = m_emulatedGaze.GetScriptStatus();
                cJSON* script = cJSON_AddObjectToObject(gaze, "script");
                cJSON_AddStringToObject(script, "file", status.file.c_str());
                if (status.loaded) {
                    cJSON_AddNumberToObject(script, "point", status.point + 1);
                    cJSON_AddNumberToObject(script, "points", status.points);
                    cJSON_AddNumberToObject(script, "pass", status.pass + 1);
                    cJSON_AddBoolToObject(script, "finished", status.finished);
                    cJSON_AddNumberToObject(script, "seconds", status.seconds);
                } else {
                    cJSON_AddStringToObject(script, "error", status.error.c_str());
                }
            }
        }

        cJSON* views = cJSON_AddArrayToObject(root, "views");
        for (const auto& captured : m_capturedViews) {
            cJSON* view = cJSON_CreateObject();
            cJSON_AddNumberToObject(view, "index", captured.index);
            cJSON_AddStringToObject(view, "file", captured.file.c_str());
            cJSON_AddItemToObject(view, "fovDegrees", makeFov(captured.view.fov));
            cJSON_AddItemToObject(view, "pose", makePose(captured.view.pose));
            cJSON_AddItemToObject(view, "poseInOrigin", makePose(captured.poseInOrigin));
            cJSON_AddNumberToObject(view, "imageArrayIndex", captured.view.subImage.imageArrayIndex);
            cJSON_AddItemToObject(view, "imageRect", makeRect(captured.view.subImage.imageRect));
            const Swapchain& swapchain = *captured.swapchain;
            cJSON* sc = cJSON_AddObjectToObject(view, "swapchain");
            cJSON_AddStringToObject(sc, "handle", fmt::format("{}", (void*)captured.view.subImage.swapchain).c_str());
            cJSON_AddNumberToObject(sc, "width", swapchain.xrDesc.width);
            cJSON_AddNumberToObject(sc, "height", swapchain.xrDesc.height);
            cJSON_AddNumberToObject(sc, "arraySize", swapchain.xrDesc.arraySize);
            cJSON_AddNumberToObject(sc, "mipCount", swapchain.xrDesc.mipCount);
            cJSON_AddNumberToObject(sc, "sampleCount", swapchain.xrDesc.sampleCount);
            cJSON_AddNumberToObject(sc, "format", (double)swapchain.xrDesc.format);
            cJSON_AddStringToObject(
                sc, "dxgiFormat", phantomhmd::Capture::GetFormatName(swapchain.dxgiFormatForSubmission));
            cJSON_AddItemToArray(views, view);
        }

        cJSON* composites = cJSON_AddArrayToObject(root, "composite");
        for (uint32_t eye = 0; eye < xr::StereoView::Count; eye++) {
            if (m_capturedComposite[eye].empty()) {
                continue;
            }
            cJSON* composite = cJSON_CreateObject();
            cJSON_AddStringToObject(composite, "eye", eye ? "right" : "left");
            cJSON_AddStringToObject(composite, "file", m_capturedComposite[eye].c_str());
            cJSON_AddNumberToObject(composite, "width", m_quadInspectInfo[eye].size.w);
            cJSON_AddNumberToObject(composite, "height", m_quadInspectInfo[eye].size.h);
            cJSON_AddItemToObject(composite, "outerFovDegrees", makeFov(m_quadInspectInfo[eye].outerFov));
            cJSON_AddItemToObject(composite, "innerFovDegrees", makeFov(m_quadInspectInfo[eye].innerFov));
            cJSON_AddItemToArray(composites, composite);
        }
        if (!m_capturedViewer.empty()) {
            cJSON_AddStringToObject(root, "viewer", m_capturedViewer.c_str());
            const phantomhmd::ViewerView& view = phantomhmd::ViewerView::Get();
            cJSON_AddStringToObject(root, "viewerLayout", phantomhmd::GetViewerLayoutName(view.GetLayout()));
            cJSON_AddNumberToObject(root, "viewerZoom", view.GetZoom());
        }

        cJSON* preset = cJSON_AddObjectToObject(root, "preset");
        cJSON_AddStringToObject(preset, "name", m_headsetPreset.name.c_str());
        cJSON_AddStringToObject(preset, "systemName", m_headsetPreset.systemName.c_str());
        cJSON_AddNumberToObject(preset, "vendorId", m_headsetPreset.vendorId);
        cJSON_AddNumberToObject(preset, "refreshRate", m_headsetPreset.refreshRate);
        cJSON_AddNumberToObject(preset, "width", m_headsetPreset.width);
        cJSON_AddNumberToObject(preset, "height", m_headsetPreset.height);
        cJSON* presetFov = cJSON_AddArrayToObject(preset, "fovDegrees");
        for (const auto& fov : m_headsetPreset.fovDegrees) {
            cJSON_AddItemToArray(presetFov, cJSON_CreateFloatArray(fov, 4));
        }
        cJSON_AddNumberToObject(preset, "ipdMillimeters", m_headsetPreset.ipdMillimeters);
        cJSON_AddNumberToObject(preset, "cantDegrees", m_headsetPreset.cantDegrees);
        cJSON_AddNumberToObject(preset, "outerDensity", m_headsetPreset.outerDensity);
        cJSON_AddNumberToObject(preset, "innerDensity", m_headsetPreset.innerDensity);
        cJSON_AddNumberToObject(preset, "innerFovFraction", m_headsetPreset.innerFovFraction);
        cJSON_AddNumberToObject(preset, "innerFovFractionFoveated", m_headsetPreset.innerFovFractionFoveated);
        if (!m_headsetPreset.file.empty()) {
            cJSON_AddStringToObject(preset, "file", xr::wide_to_utf8(m_headsetPreset.file.wstring()).c_str());
        }

        cJSON* inspection = cJSON_AddObjectToObject(root, "inspection");
        const phantomhmd::InspectionConfig inspect = m_inspection.GetConfig();
        cJSON_AddStringToObject(inspection, "insetView", phantomhmd::Inspection::GetInsetViewName(inspect.insetView));
        cJSON_AddBoolToObject(inspection, "insetOutline", m_headInput.IsInsetOutlineEnabled());
        cJSON_AddNumberToObject(inspection, "magnifier", inspect.magnifier);
        cJSON_AddBoolToObject(inspection, "reticle", inspect.reticle);
        cJSON_AddBoolToObject(inspection, "perfHud", m_perfHud.IsEnabled());

        const phantomhmd::FrameSummary summary = m_frameStats.GetSummary();
        cJSON* performance = cJSON_AddObjectToObject(root, "performance");
        cJSON_AddNumberToObject(performance, "fps", summary.fps);
        cJSON_AddNumberToObject(performance, "frameMs", summary.intervalMs);
        cJSON_AddNumberToObject(performance, "missedLastSecond", summary.missed);
        cJSON_AddNumberToObject(performance, "missedTotal", (double)summary.totalMissed);
        cJSON_AddNumberToObject(performance, "waitFrameMs", summary.waitMs);
        cJSON_AddNumberToObject(performance, "beginToEndMs", summary.beginToEndMs);
        cJSON_AddNumberToObject(performance, "endFrameMs", summary.endFrameMs);
        cJSON_AddNumberToObject(performance, "appGpuMs", summary.appGpuMs);
        cJSON_AddNumberToObject(performance, "compositorGpuMs", summary.compositorGpuMs);
        cJSON_AddNumberToObject(performance, "pixels", (double)summary.pixels);
        cJSON_AddNumberToObject(performance, "stereoEquivalentPixels", (double)summary.stereoEquivalentPixels);

        const std::string settingsText = phantomhmd::Settings::Get().Serialize();
        if (cJSON* settings = cJSON_Parse(settingsText.c_str())) {
            cJSON_AddItemToObject(root, "settings", settings);
        }

        char* text = cJSON_Print(root);
        std::string json = text ? std::string(text) + "\n" : "{}\n";
        cJSON_free(text);
        cJSON_Delete(root);
        return json;
    }

    // The viewer window thread, 4 times a second.
    std::vector<phantomhmd::HudLine> OpenXrRuntime::getPerfHudLines(bool full) const {
        std::vector<phantomhmd::HudLine> lines;
        constexpr uint32_t dim = 0xa0a0a0, warning = 0xffb040, error = 0xff6060;

        if (!m_apiLayerWarning.empty() && (full || GetTickCount64() < g_layerWarningUntil)) {
            lines.push_back({m_apiLayerWarning, error});
        }

        // The app's window doesn't have the keyboard focus, so its keys (Escape...) don't reach it. Not while the
        // settings panel has it (the user is typing there), nor for an app without a window.
        if (phantomhmd::Settings::Get().GetNumber("viewer_focus_warning", 1.f) != 0.f &&
            !phantomhmd::UiMode::AppHasFocus()) {
            const HWND foreground = GetForegroundWindow();
            wchar_t className[64]{};
            if (foreground) {
                GetClassNameW(foreground, className, (int)std::size(className));
            }
            const HWND app = wcscmp(className, L"PhantomHMDSettingsPanel") ? phantomhmd::UiMode::FindAppWindow() : nullptr;
            if (app) {
                const bool clickFocuses = phantomhmd::Settings::Get().GetNumber("viewer_focus_app", 1.f) != 0.f;
                lines.push_back({IsIconic(app) ? "No keyboard focus: the game's window is minimized"
                                 : clickFocuses
                                     ? "No keyboard focus: keys don't reach the game. Click the viewer to give it the focus"
                                     : "No keyboard focus: keys don't reach the game. Click its window to give it the focus",
                                 warning});
            }
        }

        if (full) {
            const phantomhmd::FrameSummary s = m_frameStats.GetSummary();
            lines.push_back({fmt::format("{:.1f} fps, pacer {:.0f} Hz, {} missed in the last second ({} in all)",
                                         s.fps,
                                         s.refreshRate,
                                         s.missed,
                                         s.totalMissed),
                             s.missed ? warning : 0xffffff});
            lines.push_back(
                {fmt::format("frame {:.2f} ms (min {:.2f}, max {:.2f})", s.intervalMs, s.intervalMinMs, s.intervalMaxMs)});
            lines.push_back({fmt::format("xrWaitFrame {:.2f} ms, then the app: {:.2f} ms to xrBeginFrame, {:.2f} ms to "
                                         "xrEndFrame",
                                         s.waitMs,
                                         s.beforeBeginMs,
                                         s.beginToEndMs)});
            lines.push_back(
                {fmt::format("xrEndFrame {:.2f} ms CPU, compositor GPU {}", s.endFrameMs, formatMs(s.compositorGpuMs))});
            lines.push_back(
                {fmt::format("app GPU ~{} (between the xrBeginFrame and xrEndFrame markers)", formatMs(s.appGpuMs)), dim});
            if (s.views == 4 && s.stereoEquivalentPixels) {
                lines.push_back({fmt::format("{:.2f} MP in 4 views: {:.0f}% of stereo at the inner density ({:.2f} MP)",
                                             s.pixels / 1e6,
                                             100.0 * s.pixels / s.stereoEquivalentPixels,
                                             s.stereoEquivalentPixels / 1e6)});
            } else if (s.views) {
                lines.push_back({fmt::format("{:.2f} MP in {} views", s.pixels / 1e6, s.views)});
            }
            std::string layers;
            for (const auto& name : m_apiLayers) {
                layers += (layers.empty() ? "" : ", ") + name;
            }
            lines.push_back({"API layers: " + (layers.empty() ? std::string("none") : layers), dim});
        }

        const std::string status = m_capture.GetStatus();
        if (!status.empty()) {
            lines.push_back({status, 0x60d0ff});
        }
        return lines;
    }

} // namespace virtualdesktop_openxr

#endif
