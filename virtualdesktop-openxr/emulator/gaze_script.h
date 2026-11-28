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

// PhantomHMD gaze scripts: a list of gaze targets and timings the emulated gaze replays (gaze source "script").
//
// Files are in %LOCALAPPDATA%\PhantomHMD\gaze_scripts\ (example.json is written there when the folder is created):
//   {
//     "loop": true,                          optional, default true: start again after the last point
//     "points": [
//       {"x": 0, "y": 0, "fixation_ms": 1000},
//       {"x": -20, "y": 5, "fixation_ms": 400},
//       {"x": 15, "y": -10, "fixation_ms": 400, "saccade_ms": 0},
//       {"x": 0, "y": 0, "fixation_ms": 150, "lost": true}
//     ]
//   }
// - x is degrees to the right and y degrees up, from the centre of the view (the same angles the gaze reports).
// - fixation_ms: how long the gaze stays on the point once there (at least 1 ms).
// - saccade_ms (optional): how long the saccade to the point takes. Left out, it follows the main sequence
//   (21 ms + 2.2 ms/deg, like the other saccade sources); 0 jumps.
// - lost (optional): the gaze is lost while it is on the point (eg: a blink). The saccade to it is not.
// The gaze starts on the first point (no saccade). When looping, the saccade from the last point back to the first
// uses the first point's saccade_ms.
//
// The gaze is a function of the time since the script started, so a script replays the same way every time it is
// restarted (on session start, when the source becomes "script", and with K while looking).

#ifdef PHANTOM_HMD

namespace phantomhmd {

    struct GazeScriptPoint {
        float x{0}, y{0};          // radians
        double saccadeSeconds{0};  // to this point, from the one before
        double fixationSeconds{0};
        bool lost{false};
    };

    // Where a script is at a given time.
    struct GazeScriptState {
        float x{0}, y{0};  // radians
        bool valid{true};
        uint32_t point{0};  // the point the gaze is on or moving to
        uint32_t pass{0};   // completed loops
        bool finished{false};
    };

    class GazeScript {
      public:
        // Nothing on failure, with the reason in `error`.
        static std::optional<GazeScript> Load(const std::filesystem::path& path, std::string& error);

        GazeScriptState Evaluate(double seconds) const;

        size_t GetPointCount() const {
            return m_points.size();
        }
        bool IsLooping() const {
            return m_loop;
        }
        // One pass: the first point's fixation, then the saccades and fixations of the others (and, when looping,
        // the saccade back to the first point).
        double GetPassSeconds() const;

      private:
        GazeScriptState AtPoint(uint32_t index, bool fixating) const;

        std::vector<GazeScriptPoint> m_points;
        bool m_loop{true};
    };

    // %LOCALAPPDATA%\PhantomHMD\gaze_scripts (created with example.json when missing).
    std::filesystem::path GetGazeScriptsFolder();
    // The .json files in the folder, by name.
    std::vector<std::string> ListGazeScripts();
    // The setting gaze_script: a file name in the folder, or an absolute path.
    std::filesystem::path ResolveGazeScript(const std::string& setting);

} // namespace phantomhmd

#endif
