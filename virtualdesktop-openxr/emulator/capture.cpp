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

#include "capture.h"

#include <DirectXPackedVector.h>
#include <wincodec.h>
#pragma comment(lib, "windowscodecs.lib")

#include "log.h"
#include "settings.h"

namespace phantomhmd {

    using namespace virtualdesktop_openxr::log;

    namespace {

        // How long a capture's status shows.
        constexpr double k_statusSeconds = 10.0;
        // Give up on copies that the GPU hasn't finished after this long.
        constexpr double k_readbackTimeoutSeconds = 5.0;

        enum class Layout { Unsupported, Rgba8, Bgra8, Rgb10A2, Rg11B10Float, Rgba16Float, Rgba16Unorm, Rgba32Float };

        Layout getLayout(DXGI_FORMAT format) {
            switch (format) {
            case DXGI_FORMAT_R8G8B8A8_TYPELESS:
            case DXGI_FORMAT_R8G8B8A8_UNORM:
            case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
                return Layout::Rgba8;
            case DXGI_FORMAT_B8G8R8A8_TYPELESS:
            case DXGI_FORMAT_B8G8R8A8_UNORM:
            case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
            case DXGI_FORMAT_B8G8R8X8_TYPELESS:
            case DXGI_FORMAT_B8G8R8X8_UNORM:
            case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
                return Layout::Bgra8;
            case DXGI_FORMAT_R10G10B10A2_TYPELESS:
            case DXGI_FORMAT_R10G10B10A2_UNORM:
                return Layout::Rgb10A2;
            case DXGI_FORMAT_R11G11B10_FLOAT:
                return Layout::Rg11B10Float;
            case DXGI_FORMAT_R16G16B16A16_TYPELESS:
            case DXGI_FORMAT_R16G16B16A16_FLOAT:
                return Layout::Rgba16Float;
            case DXGI_FORMAT_R16G16B16A16_UNORM:
                return Layout::Rgba16Unorm;
            case DXGI_FORMAT_R32G32B32A32_TYPELESS:
            case DXGI_FORMAT_R32G32B32A32_FLOAT:
                return Layout::Rgba32Float;
            default:
                return Layout::Unsupported;
            }
        }

        uint32_t getBytesPerPixel(Layout layout) {
            switch (layout) {
            case Layout::Rgba8:
            case Layout::Bgra8:
            case Layout::Rgb10A2:
            case Layout::Rg11B10Float:
                return 4;
            case Layout::Rgba16Float:
            case Layout::Rgba16Unorm:
                return 8;
            case Layout::Rgba32Float:
                return 16;
            default:
                return 0;
            }
        }

        bool isEightBit(Layout layout) {
            return layout == Layout::Rgba8 || layout == Layout::Bgra8;
        }

        bool isFloat(Layout layout) {
            return layout == Layout::Rg11B10Float || layout == Layout::Rgba16Float || layout == Layout::Rgba32Float;
        }

        // A non-8-bit pixel as RGB (float formats: linear values).
        void decodePixel(Layout layout, const uint8_t* p, float rgb[3]) {
            using namespace DirectX::PackedVector;
            switch (layout) {
            case Layout::Rgb10A2: {
                const uint32_t v = *reinterpret_cast<const uint32_t*>(p);
                rgb[0] = (v & 1023) / 1023.f;
                rgb[1] = ((v >> 10) & 1023) / 1023.f;
                rgb[2] = ((v >> 20) & 1023) / 1023.f;
                break;
            }
            case Layout::Rg11B10Float: {
                XMFLOAT3PK packed;
                packed.v = *reinterpret_cast<const uint32_t*>(p);
                DirectX::XMFLOAT3 value;
                DirectX::XMStoreFloat3(&value, XMLoadFloat3PK(&packed));
                rgb[0] = value.x;
                rgb[1] = value.y;
                rgb[2] = value.z;
                break;
            }
            case Layout::Rgba16Float: {
                const HALF* h = reinterpret_cast<const HALF*>(p);
                for (int i = 0; i < 3; i++) {
                    rgb[i] = XMConvertHalfToFloat(h[i]);
                }
                break;
            }
            case Layout::Rgba16Unorm: {
                const uint16_t* u = reinterpret_cast<const uint16_t*>(p);
                for (int i = 0; i < 3; i++) {
                    rgb[i] = u[i] / 65535.f;
                }
                break;
            }
            case Layout::Rgba32Float: {
                const float* f = reinterpret_cast<const float*>(p);
                for (int i = 0; i < 3; i++) {
                    rgb[i] = f[i];
                }
                break;
            }
            default:
                rgb[0] = rgb[1] = rgb[2] = 0;
                break;
            }
        }

        constexpr uint32_t makeFourCC(char a, char b, char c, char d) {
            return (uint32_t)(uint8_t)a | ((uint32_t)(uint8_t)b << 8) | ((uint32_t)(uint8_t)c << 16) |
                   ((uint32_t)(uint8_t)d << 24);
        }

        uint8_t toByte(float value) {
            return (uint8_t)std::clamp((int)std::lround(value * 255.f), 0, 255);
        }

        float linearToSrgb(float value) {
            value = std::clamp(std::isfinite(value) ? value : 0.f, 0.f, 1.f);
            return value <= 0.0031308f ? value * 12.92f : 1.055f * std::pow(value, 1.f / 2.4f) - 0.055f;
        }

        // Tightly packed BGR rows (what the PNG encoder takes), alpha dropped: projection views are opaque.
        std::vector<uint8_t> toBgr(Layout layout, const std::vector<uint8_t>& pixels, uint32_t width, uint32_t height) {
            std::vector<uint8_t> bgr((size_t)width * height * 3);
            const uint32_t bytesPerPixel = getBytesPerPixel(layout);
            const size_t count = (size_t)width * height;
            for (size_t i = 0; i < count; i++) {
                const uint8_t* p = pixels.data() + i * bytesPerPixel;
                uint8_t* out = bgr.data() + i * 3;
                if (layout == Layout::Rgba8) {
                    out[0] = p[2];
                    out[1] = p[1];
                    out[2] = p[0];
                } else if (layout == Layout::Bgra8) {
                    out[0] = p[0];
                    out[1] = p[1];
                    out[2] = p[2];
                } else {
                    float rgb[3];
                    decodePixel(layout, p, rgb);
                    for (int c = 0; c < 3; c++) {
                        out[2 - c] = toByte(isFloat(layout) ? linearToSrgb(rgb[c]) : std::clamp(rgb[c], 0.f, 1.f));
                    }
                }
            }
            return bgr;
        }

        void writePng(IWICImagingFactory* factory,
                      const std::filesystem::path& path,
                      const std::vector<uint8_t>& bgr,
                      uint32_t width,
                      uint32_t height) {
            ComPtr<IWICStream> stream;
            CHECK_HRCMD(factory->CreateStream(stream.ReleaseAndGetAddressOf()));
            CHECK_HRCMD(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE));
            ComPtr<IWICBitmapEncoder> encoder;
            CHECK_HRCMD(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.ReleaseAndGetAddressOf()));
            CHECK_HRCMD(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache));
            ComPtr<IWICBitmapFrameEncode> frame;
            ComPtr<IPropertyBag2> properties;
            CHECK_HRCMD(encoder->CreateNewFrame(frame.ReleaseAndGetAddressOf(), properties.ReleaseAndGetAddressOf()));
            CHECK_HRCMD(frame->Initialize(properties.Get()));
            CHECK_HRCMD(frame->SetSize(width, height));
            WICPixelFormatGUID pixelFormat = GUID_WICPixelFormat24bppBGR;
            CHECK_HRCMD(frame->SetPixelFormat(&pixelFormat));
            if (pixelFormat != GUID_WICPixelFormat24bppBGR) {
                throw std::runtime_error("The PNG encoder does not take 24bpp BGR");
            }
            CHECK_HRCMD(frame->WritePixels(height, width * 3, (UINT)bgr.size(), const_cast<BYTE*>(bgr.data())));
            CHECK_HRCMD(frame->Commit());
            CHECK_HRCMD(encoder->Commit());
        }

        // A DDS file with a DX10 header: the raw pixels in their DXGI format.
        void writeDds(const std::filesystem::path& path,
                      DXGI_FORMAT format,
                      const std::vector<uint8_t>& pixels,
                      uint32_t width,
                      uint32_t height,
                      uint32_t bytesPerPixel) {
            struct PixelFormat {
                uint32_t size, flags, fourCC, rgbBitCount, rMask, gMask, bMask, aMask;
            };
            struct Header {
                uint32_t size, flags, height, width, pitchOrLinearSize, depth, mipMapCount, reserved1[11];
                PixelFormat pixelFormat;
                uint32_t caps, caps2, caps3, caps4, reserved2;
            };
            struct HeaderDx10 {
                uint32_t dxgiFormat, resourceDimension, miscFlag, arraySize, miscFlags2;
            };
            static_assert(sizeof(Header) == 124);

            Header header{};
            header.size = sizeof(Header);
            header.flags = 0x1 | 0x2 | 0x4 | 0x8 | 0x1000;  // caps, height, width, pitch, pixel format
            header.height = height;
            header.width = width;
            header.pitchOrLinearSize = width * bytesPerPixel;
            header.mipMapCount = 1;
            header.pixelFormat.size = sizeof(PixelFormat);
            header.pixelFormat.flags = 0x4;  // fourCC
            header.pixelFormat.fourCC = makeFourCC('D', 'X', '1', '0');
            header.caps = 0x1000;  // texture
            HeaderDx10 dx10{};
            dx10.dxgiFormat = format;
            dx10.resourceDimension = 3;  // texture 2D
            dx10.arraySize = 1;

            std::ofstream file(path, std::ios::binary);
            const uint32_t magic = makeFourCC('D', 'D', 'S', ' ');
            file.write(reinterpret_cast<const char*>(&magic), sizeof(magic));
            file.write(reinterpret_cast<const char*>(&header), sizeof(header));
            file.write(reinterpret_cast<const char*>(&dx10), sizeof(dx10));
            file.write(reinterpret_cast<const char*>(pixels.data()), pixels.size());
            if (!file) {
                throw std::runtime_error("Failed to write " + path.string());
            }
        }

        void writeText(const std::filesystem::path& path, const std::string& text) {
            std::ofstream file(path, std::ios::binary);
            file.write(text.data(), text.size());
            if (!file) {
                throw std::runtime_error("Failed to write " + path.string());
            }
        }

        std::string sanitize(const std::string& name) {
            std::string result;
            for (const char c : name) {
                result += (std::isalnum((unsigned char)c) || c == '-' || c == '_' || c == '.') ? c : '_';
            }
            return result.substr(0, 64);
        }

        double qpcSeconds(LONGLONG delta) {
            LARGE_INTEGER frequency{};
            QueryPerformanceFrequency(&frequency);
            return (double)delta / frequency.QuadPart;
        }

        LONGLONG qpcNow() {
            LARGE_INTEGER now{};
            QueryPerformanceCounter(&now);
            return now.QuadPart;
        }

    } // namespace

    std::filesystem::path CaptureConfig::GetDefaultFolder() {
        PWSTR pictures = nullptr;
        std::filesystem::path folder;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Pictures, 0, nullptr, &pictures))) {
            folder = std::filesystem::path(pictures) / L"PhantomHMD";
        } else {
            folder = Settings::Get().GetFolder() / L"captures";
        }
        CoTaskMemFree(pictures);
        return folder;
    }

    CaptureConfig CaptureConfig::Load() {
        auto& settings = Settings::Get();
        CaptureConfig config;
        const std::string folder = settings.GetString("capture_folder", "");
        config.folder = folder.empty() ? GetDefaultFolder() : std::filesystem::path(xr::utf8_to_wide(folder));
        config.frameTimingSeconds = std::clamp(settings.GetNumber("frame_timing_seconds", 10.f), 1.f, 60.f);
        return config;
    }

    void CaptureConfig::Store() const {
        auto& settings = Settings::Get();
        settings.SetString("capture_folder", folder == GetDefaultFolder() ? "" : xr::wide_to_utf8(folder.wstring()));
        settings.SetNumber("frame_timing_seconds", std::round(frameTimingSeconds));
    }

    Capture::~Capture() {
        Stop();
    }

    void Capture::Start() {
        SetConfig(CaptureConfig::Load());
        m_requested = false;
        m_collecting.reset();
        m_reading.clear();
        if (!m_writer.joinable()) {
            m_stopWriter = false;
            m_writer = std::thread([this] { WriterMain(); });
        }
    }

    void Capture::Stop() {
        m_collecting.reset();
        m_reading.clear();
        if (m_writer.joinable()) {
            {
                std::unique_lock lock(m_mutex);
                m_stopWriter = true;
            }
            m_writerWake.notify_all();
            m_writer.join();
        }
    }

    void Capture::Request() {
        m_requested = true;
    }

    bool Capture::TakeRequest() {
        return m_requested.exchange(false);
    }

    void Capture::BeginFrame() {
        m_collecting = std::make_unique<Job>();
        m_collecting->started = qpcNow();
    }

    std::string Capture::AddImage(ID3D11Device* device,
                                  ID3D11DeviceContext* context,
                                  const std::string& name,
                                  ID3D11Texture2D* texture,
                                  UINT subresource,
                                  const D3D11_BOX& box,
                                  DXGI_FORMAT format) {
        if (!m_collecting || !texture || box.right <= box.left || box.bottom <= box.top) {
            return "";
        }
        const Layout layout = getLayout(format);
        if (layout == Layout::Unsupported) {
            ErrorLog("Capture: %s has an unsupported format (%s)\n", name.c_str(), GetFormatName(format));
            return "";
        }

        D3D11_TEXTURE2D_DESC sourceDesc;
        texture->GetDesc(&sourceDesc);
        if (sourceDesc.SampleDesc.Count != 1) {
            return "";
        }

        Image image;
        image.name = name;
        image.format = format;
        image.width = box.right - box.left;
        image.height = box.bottom - box.top;

        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = image.width;
        desc.Height = image.height;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = sourceDesc.Format;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, image.staging.ReleaseAndGetAddressOf()))) {
            ErrorLog("Capture: failed to create a staging texture for %s\n", name.c_str());
            return "";
        }
        context->CopySubresourceRegion(image.staging.Get(), 0, 0, 0, 0, texture, subresource, &box);
        m_collecting->images.push_back(std::move(image));
        return name + (isEightBit(layout) ? ".png" : ".dds");
    }

    void Capture::EndFrame(const std::string& folderName, std::string metadataJson, std::string frameTimingCsv) {
        if (!m_collecting) {
            return;
        }
        m_collecting->folderName = sanitize(folderName);
        m_collecting->metadata = std::move(metadataJson);
        m_collecting->csv = std::move(frameTimingCsv);
        m_reading.push_back(std::move(m_collecting));
        SetStatus("Capturing...");
    }

    void Capture::Poll(ID3D11DeviceContext* context) {
        for (auto it = m_reading.begin(); it != m_reading.end();) {
            Job& job = **it;
            const bool timedOut = qpcSeconds(qpcNow() - job.started) > k_readbackTimeoutSeconds;
            bool done = true;
            for (auto& image : job.images) {
                if (image.ready || !image.staging) {
                    continue;
                }
                D3D11_MAPPED_SUBRESOURCE mapped{};
                const HRESULT hr = context->Map(image.staging.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
                if (hr == DXGI_ERROR_WAS_STILL_DRAWING && !timedOut) {
                    done = false;
                    continue;
                }
                if (SUCCEEDED(hr)) {
                    const uint32_t rowBytes = image.width * getBytesPerPixel(getLayout(image.format));
                    image.pixels.resize((size_t)rowBytes * image.height);
                    for (uint32_t y = 0; y < image.height; y++) {
                        memcpy(image.pixels.data() + (size_t)y * rowBytes,
                               static_cast<const uint8_t*>(mapped.pData) + (size_t)y * mapped.RowPitch,
                               rowBytes);
                    }
                    context->Unmap(image.staging.Get(), 0);
                    image.ready = true;
                } else {
                    ErrorLog("Capture: failed to read back %s: 0x%08x\n", image.name.c_str(), hr);
                }
                image.staging.Reset();
            }
            if (!done) {
                ++it;
                continue;
            }
            {
                std::unique_lock lock(m_mutex);
                m_writeQueue.push_back(std::move(*it));
            }
            m_writerWake.notify_all();
            it = m_reading.erase(it);
        }
    }

    void Capture::WriterMain() {
        const HRESULT coInit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        while (true) {
            std::unique_ptr<Job> job;
            {
                std::unique_lock lock(m_mutex);
                m_writerWake.wait(lock, [&] { return m_stopWriter || !m_writeQueue.empty(); });
                if (m_writeQueue.empty()) {
                    break;
                }
                job = std::move(m_writeQueue.front());
                m_writeQueue.pop_front();
            }
            try {
                Write(*job);
            } catch (std::exception& exc) {
                ErrorLog("Capture failed: %s\n", exc.what());
                SetStatus(std::string("Capture failed: ") + exc.what());
            }
        }
        if (SUCCEEDED(coInit)) {
            CoUninitialize();
        }
    }

    void Capture::Write(Job& job) {
        const std::filesystem::path root = GetConfig().folder;
        std::filesystem::create_directories(root);
        std::filesystem::path folder = root / job.folderName;
        for (int i = 2; std::filesystem::exists(folder); i++) {
            folder = root / fmt::format("{}-{}", job.folderName, i);
        }
        std::filesystem::create_directories(folder);

        ComPtr<IWICImagingFactory> factory;
        CHECK_HRCMD(CoCreateInstance(
            CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.ReleaseAndGetAddressOf())));

        uint32_t files = 0;
        for (auto& image : job.images) {
            if (!image.ready) {
                continue;
            }
            const Layout layout = getLayout(image.format);
            if (isEightBit(layout)) {
                writePng(factory.Get(),
                         folder / (image.name + ".png"),
                         toBgr(layout, image.pixels, image.width, image.height),
                         image.width,
                         image.height);
                files++;
            } else {
                writeDds(folder / (image.name + ".dds"),
                         image.format,
                         image.pixels,
                         image.width,
                         image.height,
                         getBytesPerPixel(layout));
                writePng(factory.Get(),
                         folder / (image.name + "-preview.png"),
                         toBgr(layout, image.pixels, image.width, image.height),
                         image.width,
                         image.height);
                files += 2;
            }
            image.pixels = {};
        }
        writeText(folder / "metadata.json", job.metadata);
        writeText(folder / "frametiming.csv", job.csv);
        files += 2;

        Log("Capture saved to %s (%u files)\n", folder.string().c_str(), files);
        {
            std::unique_lock lock(m_mutex);
            m_lastFolder = folder;
        }
        SetStatus(fmt::format("Capture saved: {} ({} files)", folder.filename().string(), files));
    }

    CaptureConfig Capture::GetConfig() const {
        std::unique_lock lock(m_mutex);
        return m_config;
    }

    void Capture::SetConfig(const CaptureConfig& config) {
        std::unique_lock lock(m_mutex);
        m_config = config;
        m_config.frameTimingSeconds = std::clamp(m_config.frameTimingSeconds, 1.f, 60.f);
        if (m_config.folder.empty()) {
            m_config.folder = CaptureConfig::GetDefaultFolder();
        }
    }

    void Capture::SetStatus(const std::string& status) {
        std::unique_lock lock(m_mutex);
        m_status = status;
        m_statusTime = qpcNow();
    }

    std::string Capture::GetStatus() const {
        std::unique_lock lock(m_mutex);
        if (m_status.empty() || qpcSeconds(qpcNow() - m_statusTime) > k_statusSeconds) {
            return "";
        }
        return m_status;
    }

    std::filesystem::path Capture::GetLastFolder() const {
        std::unique_lock lock(m_mutex);
        return m_lastFolder;
    }

    const char* Capture::GetFormatName(DXGI_FORMAT format) {
#define FORMAT_NAME(name)                                                                                              \
    case DXGI_FORMAT_##name:                                                                                           \
        return "DXGI_FORMAT_" #name;
        switch (format) {
            FORMAT_NAME(R8G8B8A8_TYPELESS)
            FORMAT_NAME(R8G8B8A8_UNORM)
            FORMAT_NAME(R8G8B8A8_UNORM_SRGB)
            FORMAT_NAME(B8G8R8A8_TYPELESS)
            FORMAT_NAME(B8G8R8A8_UNORM)
            FORMAT_NAME(B8G8R8A8_UNORM_SRGB)
            FORMAT_NAME(B8G8R8X8_TYPELESS)
            FORMAT_NAME(B8G8R8X8_UNORM)
            FORMAT_NAME(B8G8R8X8_UNORM_SRGB)
            FORMAT_NAME(R10G10B10A2_TYPELESS)
            FORMAT_NAME(R10G10B10A2_UNORM)
            FORMAT_NAME(R11G11B10_FLOAT)
            FORMAT_NAME(R16G16B16A16_TYPELESS)
            FORMAT_NAME(R16G16B16A16_FLOAT)
            FORMAT_NAME(R16G16B16A16_UNORM)
            FORMAT_NAME(R32G32B32A32_TYPELESS)
            FORMAT_NAME(R32G32B32A32_FLOAT)
            FORMAT_NAME(D16_UNORM)
            FORMAT_NAME(D24_UNORM_S8_UINT)
            FORMAT_NAME(D32_FLOAT)
            FORMAT_NAME(D32_FLOAT_S8X24_UINT)
        default:
            return "other";
        }
#undef FORMAT_NAME
    }

} // namespace phantomhmd

#endif
