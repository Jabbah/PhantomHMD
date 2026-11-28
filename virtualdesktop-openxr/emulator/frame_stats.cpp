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

#include "frame_stats.h"

namespace phantomhmd {

    namespace {

        // About a minute at 240 Hz.
        constexpr size_t k_ringSize = 16384;
        constexpr float k_missedFactor = 1.5f;

        // Mean of the values that are known (>= 0), or -1.
        struct Mean {
            double sum{0};
            uint32_t count{0};
            void add(float value) {
                if (value >= 0) {
                    sum += value;
                    count++;
                }
            }
            float get(float unknown = -1) const {
                return count ? (float)(sum / count) : unknown;
            }
        };

    } // namespace

    FrameStats::FrameStats() {
        LARGE_INTEGER frequency{};
        QueryPerformanceFrequency(&frequency);
        m_qpcFrequency = (double)frequency.QuadPart;
        m_ring.resize(k_ringSize);
        Reset();
    }

    void FrameStats::Reset() {
        std::unique_lock lock(m_mutex);
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        m_start = now.QuadPart;
        m_count = 0;
        m_totalMissed = 0;
        m_waitEnter = 0;
        m_lastWaitExit = -1;
        m_beginTime = m_endEnter = -1;
    }

    double FrameStats::Now() const {
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        return (now.QuadPart - m_start) / m_qpcFrequency;
    }

    FrameRecord* FrameStats::FindLocked(uint64_t index) {
        if (index >= m_count || m_count - index > k_ringSize) {
            return nullptr;
        }
        return &m_ring[index % k_ringSize];
    }

    void FrameStats::OnWaitFrameEnter() {
        m_waitEnter = Now();
    }

    void FrameStats::OnWaitFrameExit(double refreshRate) {
        const double now = Now();
        std::unique_lock lock(m_mutex);
        FrameRecord& record = m_ring[m_count % k_ringSize];
        record = {};
        record.index = m_count;
        record.time = now;
        record.waitMs = (float)((now - m_waitEnter) * 1e3);
        if (m_lastWaitExit >= 0) {
            record.intervalMs = (float)((now - m_lastWaitExit) * 1e3);
            record.missed = refreshRate > 0 && record.intervalMs > k_missedFactor * 1e3f / (float)refreshRate;
            if (record.missed) {
                m_totalMissed++;
            }
        }
        m_lastWaitExit = now;
        m_refreshRate = (float)refreshRate;
        m_count++;
    }

    void FrameStats::OnBeginFrame() {
        const double now = Now();
        std::unique_lock lock(m_mutex);
        // xrBeginFrame() begins the frame last waited.
        if (FrameRecord* record = FindLocked(m_count - 1)) {
            record->beforeBeginMs = (float)((now - record->time) * 1e3);
            m_beginTime = now;
        }
    }

    void FrameStats::OnEndFrameEnter() {
        const double now = Now();
        std::unique_lock lock(m_mutex);
        m_endEnter = now;
        if (FrameRecord* record = FindLocked(m_count - 1); record && m_beginTime >= 0) {
            record->beginToEndMs = (float)((now - m_beginTime) * 1e3);
        }
    }

    void FrameStats::OnEndFrameExit() {
        const double now = Now();
        std::unique_lock lock(m_mutex);
        if (FrameRecord* record = FindLocked(m_count - 1); record && m_endEnter >= 0) {
            record->endFrameMs = (float)((now - m_endEnter) * 1e3);
        }
        m_beginTime = m_endEnter = -1;
    }

    void FrameStats::SetAppGpuTime(uint32_t framesAgo, uint64_t us) {
        std::unique_lock lock(m_mutex);
        if (us && m_count > framesAgo) {
            if (FrameRecord* record = FindLocked(m_count - 1 - framesAgo)) {
                record->appGpuMs = us / 1e3f;
            }
        }
    }

    void FrameStats::SetCompositorGpuTime(uint32_t framesAgo, uint64_t us) {
        std::unique_lock lock(m_mutex);
        if (us && m_count > framesAgo) {
            if (FrameRecord* record = FindLocked(m_count - 1 - framesAgo)) {
                record->compositorGpuMs = us / 1e3f;
            }
        }
    }

    void FrameStats::SetPixels(uint32_t views, uint64_t pixels, uint64_t stereoEquivalentPixels) {
        std::unique_lock lock(m_mutex);
        if (FrameRecord* record = FindLocked(m_count - 1)) {
            record->views = views;
            record->pixels = pixels;
            record->stereoEquivalentPixels = stereoEquivalentPixels;
        }
    }

    FrameSummary FrameStats::GetSummary() const {
        std::unique_lock lock(m_mutex);
        FrameSummary summary;
        summary.refreshRate = m_refreshRate;
        summary.totalMissed = m_totalMissed;
        if (!m_count) {
            return summary;
        }

        const FrameRecord& last = m_ring[(m_count - 1) % k_ringSize];
        Mean interval, wait, beforeBegin, beginToEnd, endFrame, appGpu, compositorGpu;
        float minInterval = FLT_MAX, maxInterval = 0;
        const uint64_t available = std::min<uint64_t>(m_count, k_ringSize);
        for (uint64_t i = 0; i < available; i++) {
            const FrameRecord& record = m_ring[(m_count - 1 - i) % k_ringSize];
            if (last.time - record.time > 1.0) {
                break;
            }
            summary.frames++;
            if (record.intervalMs >= 0) {
                interval.add(record.intervalMs);
                minInterval = std::min(minInterval, record.intervalMs);
                maxInterval = std::max(maxInterval, record.intervalMs);
            }
            if (record.missed) {
                summary.missed++;
            }
            wait.add(record.waitMs);
            beforeBegin.add(record.beforeBeginMs);
            beginToEnd.add(record.beginToEndMs);
            endFrame.add(record.endFrameMs);
            appGpu.add(record.appGpuMs);
            compositorGpu.add(record.compositorGpuMs);
            if (!summary.views && record.views) {
                summary.views = record.views;
                summary.pixels = record.pixels;
                summary.stereoEquivalentPixels = record.stereoEquivalentPixels;
            }
        }

        summary.intervalMs = interval.get(0);
        summary.intervalMinMs = interval.count ? minInterval : 0;
        summary.intervalMaxMs = maxInterval;
        summary.fps = summary.intervalMs > 0 ? 1e3f / summary.intervalMs : 0;
        // A stalled app: no frame for a while.
        if (Now() - last.time > 1.0) {
            summary.fps = 0;
        }
        summary.waitMs = wait.get(0);
        summary.beforeBeginMs = beforeBegin.get(0);
        summary.beginToEndMs = beginToEnd.get(0);
        summary.endFrameMs = endFrame.get(0);
        summary.appGpuMs = appGpu.get();
        summary.compositorGpuMs = compositorGpu.get();
        return summary;
    }

    void FrameStats::GetRecentIntervals(size_t count,
                                        std::vector<float>& intervalsMs,
                                        std::vector<bool>& missed) const {
        std::unique_lock lock(m_mutex);
        intervalsMs.clear();
        missed.clear();
        const uint64_t available = std::min<uint64_t>({m_count, k_ringSize, (uint64_t)count});
        for (uint64_t i = available; i > 0; i--) {
            const FrameRecord& record = m_ring[(m_count - i) % k_ringSize];
            intervalsMs.push_back(std::max(0.f, record.intervalMs));
            missed.push_back(record.missed);
        }
    }

    std::string FrameStats::FormatCsv(double seconds) const {
        std::unique_lock lock(m_mutex);
        std::string csv =
            "frame,time_s,interval_ms,wait_ms,before_begin_ms,begin_to_end_ms,end_frame_ms,app_gpu_ms,"
            "compositor_gpu_ms,missed,views,pixels,stereo_equivalent_pixels\n";
        if (!m_count) {
            return csv;
        }
        const double lastTime = m_ring[(m_count - 1) % k_ringSize].time;
        const uint64_t available = std::min<uint64_t>(m_count, k_ringSize);
        uint64_t first = m_count - available;
        while (first < m_count && lastTime - m_ring[first % k_ringSize].time > seconds) {
            first++;
        }
        const auto value = [](float v) { return v >= 0 ? fmt::format("{:.3f}", v) : std::string(); };
        for (uint64_t i = first; i < m_count; i++) {
            const FrameRecord& r = m_ring[i % k_ringSize];
            csv += fmt::format("{},{:.6f},{},{},{},{},{},{},{},{},{},{},{}\n",
                               r.index,
                               r.time,
                               value(r.intervalMs),
                               value(r.waitMs),
                               value(r.beforeBeginMs),
                               value(r.beginToEndMs),
                               value(r.endFrameMs),
                               value(r.appGpuMs),
                               value(r.compositorGpuMs),
                               r.missed ? 1 : 0,
                               r.views,
                               r.pixels,
                               r.stereoEquivalentPixels);
        }
        return csv;
    }

} // namespace phantomhmd

#endif
