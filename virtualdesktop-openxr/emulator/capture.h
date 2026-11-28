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

#pragma once

// PhantomHMD capture: one hotkey (X while looking, or the settings panel) saves a frame to a timestamped folder under
// capture_folder:
//   view<N>-<role>.png    each projection view the app submitted, at its native resolution (its imageRect). 8-bit
//                         formats as PNG (the stored values: sRGB-encoded for sRGB formats); other formats (float,
//                         10-bit) as DDS with the raw data, plus a -preview.png (float values sRGB-encoded, clamped)
//   composite-<eye>.png   quad views: each eye's composited image, as OVRNull receives it (with the inspection view
//                         and outline when they are on)
//   viewer.png            the viewer image with its overlays (reticle, magnifier, HUD)
//   metadata.json         head pose, gaze (raw and after the pipeline), each view's FOV, pose, rect and swapchain,
//                         the preset, all settings, the app and engine, API layers, the emulator version
//   frametiming.csv       the last frame_timing_seconds of frames (see frame_stats.h)
//
// The images are copied to staging textures on the GPU in the frame the capture is taken, read back over the next
// frames without waiting, then encoded and written on a worker thread, so the app's frame loop never waits on the
// files.
//
// Settings (settings.json):
//   capture_folder        where the capture folders go (default: Pictures\PhantomHMD)
//   frame_timing_seconds  how much frame timing goes in frametiming.csv (default 10, up to 60)

#ifdef PHANTOM_HMD

namespace phantomhmd {

    struct CaptureConfig {
        std::filesystem::path folder;
        float frameTimingSeconds{10};

        static CaptureConfig Load();
        // To settings.json (without saving the file).
        void Store() const;
        static std::filesystem::path GetDefaultFolder();
    };

    class Capture {
      public:
        Capture() = default;
        ~Capture();

        Capture(const Capture&) = delete;
        Capture& operator=(const Capture&) = delete;

        void Start();
        void Stop();

        // Asks for a capture of the next frame. Any thread.
        void Request();

        // Frame thread: whether a capture was asked for (clears the request).
        bool TakeRequest();

        // Frame thread: starts collecting this frame's images (an unfinished capture is dropped).
        void BeginFrame();
        bool IsCollecting() const {
            return m_collecting != nullptr;
        }

        // Frame thread, while collecting: copies the box of the texture's subresource for writing as `name` (without
        // extension). `format` says how to read the data (the texture may be typeless). Returns the file name it
        // will write, or "" if the format isn't supported.
        std::string AddImage(ID3D11Device* device,
                             ID3D11DeviceContext* context,
                             const std::string& name,
                             ID3D11Texture2D* texture,
                             UINT subresource,
                             const D3D11_BOX& box,
                             DXGI_FORMAT format);

        // Frame thread: ends collecting. folderName is the capture's folder (made unique if it exists).
        void EndFrame(const std::string& folderName, std::string metadataJson, std::string frameTimingCsv);

        // Frame thread, every frame: reads back the copies that are done and hands complete captures to the writer.
        void Poll(ID3D11DeviceContext* context);

        CaptureConfig GetConfig() const;
        void SetConfig(const CaptureConfig& config);

        // The last capture's result, for a few seconds ("" otherwise).
        std::string GetStatus() const;
        // The last capture's folder ("" before the first one).
        std::filesystem::path GetLastFolder() const;

        static const char* GetFormatName(DXGI_FORMAT format);

      private:
        struct Image {
            std::string name;
            DXGI_FORMAT format;
            uint32_t width, height;
            ComPtr<ID3D11Texture2D> staging;
            std::vector<uint8_t> pixels;  // tightly packed rows, once read back
            bool ready{false};
        };
        struct Job {
            std::string folderName;
            std::vector<Image> images;
            std::string metadata;
            std::string csv;
            LONGLONG started{0};
        };

        void WriterMain();
        void Write(Job& job);
        void SetStatus(const std::string& status);

        std::atomic<bool> m_requested{false};
        std::unique_ptr<Job> m_collecting;
        // Collected, being read back (frame thread only).
        std::vector<std::unique_ptr<Job>> m_reading;

        mutable std::mutex m_mutex;
        CaptureConfig m_config;
        std::string m_status;
        LONGLONG m_statusTime{0};
        std::filesystem::path m_lastFolder;

        std::thread m_writer;
        std::condition_variable m_writerWake;
        std::deque<std::unique_ptr<Job>> m_writeQueue;
        bool m_stopWriter{false};
    };

} // namespace phantomhmd

#endif
