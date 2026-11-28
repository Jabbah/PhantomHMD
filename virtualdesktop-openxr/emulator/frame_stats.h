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

// PhantomHMD frame statistics: a ring buffer of per-frame timings, for the performance HUD (perf_hud.h) and the
// frametiming.csv of a capture (capture.h).
//
// A frame starts when xrWaitFrame() returns. Per frame:
//   interval        since the previous xrWaitFrame() returned (the app's frame time)
//   wait            time blocked in xrWaitFrame() (the pacer, at the preset's refresh rate)
//   before begin    xrWaitFrame() return -> xrBeginFrame()
//   begin to end    xrBeginFrame() -> xrEndFrame() (the app's CPU work for the frame, mostly)
//   end frame       time spent in xrEndFrame() (our compositing, OVRNull and the viewer, on the CPU)
//   app GPU         GPU time between the xrBeginFrame() and xrEndFrame() markers on the app's queue. Only an
//                   approximation of the app's GPU time: it includes idle gaps and misses work submitted outside.
//   compositor GPU  our GPU work in xrEndFrame() before OVRNull (resolves, quad views compositing)
//   missed          the interval was over 1.5 refresh periods
//   pixels          pixels in the projection views the app submitted, and for quad views, what stereo views
//                   covering the outer FOV at the inner views' pixel density would take
// GPU times arrive a few frames late (the timers are read without waiting) and are filled in then.
//
// The frame thread writes; any thread reads.

#ifdef PHANTOM_HMD

namespace phantomhmd {

    struct FrameRecord {
        uint64_t index{0};
        double time{0};  // seconds since Reset(), when xrWaitFrame() returned
        float intervalMs{-1};
        float waitMs{0};
        float beforeBeginMs{-1};
        float beginToEndMs{-1};
        float endFrameMs{-1};
        float appGpuMs{-1};
        float compositorGpuMs{-1};
        bool missed{false};
        uint32_t views{0};
        uint64_t pixels{0};
        uint64_t stereoEquivalentPixels{0};
    };

    struct FrameSummary {
        uint32_t frames{0};  // in the last second
        float fps{0};
        float refreshRate{0};
        uint32_t missed{0};
        uint64_t totalMissed{0};
        float intervalMs{0}, intervalMinMs{0}, intervalMaxMs{0};
        float waitMs{0};
        float beforeBeginMs{0};
        float beginToEndMs{0};
        float endFrameMs{0};
        float appGpuMs{-1};         // -1 when unknown
        float compositorGpuMs{-1};  // -1 when unknown
        uint32_t views{0};
        uint64_t pixels{0};
        uint64_t stereoEquivalentPixels{0};
    };

    class FrameStats {
      public:
        FrameStats();

        void Reset();

        // Frame thread, from frame.cpp.
        void OnWaitFrameEnter();
        void OnWaitFrameExit(double refreshRate);
        void OnBeginFrame();
        void OnEndFrameEnter();
        void OnEndFrameExit();
        // GPU times (microseconds, 0 = not available) for the frame `framesAgo` frames before the current one.
        void SetAppGpuTime(uint32_t framesAgo, uint64_t us);
        void SetCompositorGpuTime(uint32_t framesAgo, uint64_t us);
        void SetPixels(uint32_t views, uint64_t pixels, uint64_t stereoEquivalentPixels);

        // Averages over the last second of frames.
        FrameSummary GetSummary() const;
        // The last `count` frame intervals (ms; oldest first) and whether each was missed.
        void GetRecentIntervals(size_t count, std::vector<float>& intervalsMs, std::vector<bool>& missed) const;
        // The last `seconds` of frames as CSV, with a header row.
        std::string FormatCsv(double seconds) const;

      private:
        double Now() const;
        FrameRecord* FindLocked(uint64_t index);

        mutable std::mutex m_mutex;
        std::vector<FrameRecord> m_ring;
        uint64_t m_count{0};  // frames recorded so far; the current one is m_count - 1
        uint64_t m_totalMissed{0};
        float m_refreshRate{0};

        // Frame thread only.
        LONGLONG m_start{0};
        double m_qpcFrequency{1};
        double m_waitEnter{0};
        double m_lastWaitExit{-1};
        double m_beginTime{-1};
        double m_endEnter{-1};
    };

} // namespace phantomhmd

#endif
