# PhantomHMD

**Work in progress.** PhantomHMD is a desktop OpenXR runtime for testing VR applications without wearing a headset. It pretends to be a headset and shows the rendered views in a window on your desktop; mouse and keyboard stand in for head and eye tracking.

The main goal is testing **Varjo quad views** (`XR_VARJO_quad_views` + `XR_VARJO_foveated_rendering`) with an emulated, mouse-driven eye gaze, on machines that have no eye-tracked headset.

PhantomHMD is a fork of [mbucchia/VirtualDesktop-OpenXR](https://github.com/mbucchia/VirtualDesktop-OpenXR) (VDXR) by Matthieu Bucchianeri, and builds on its `OVRNull` fake headset backend. It is not affiliated with or endorsed by Virtual Desktop, Inc. or the upstream author.

## Status

| Feature | State |
|---|---|
| Runs OpenXR apps (D3D11, D3D12, Vulkan, OpenGL) on an emulated headset | Works (inherited from VDXR's OVRNull) |
| Independent of Virtual Desktop (always uses the emulated headset) | Works |
| Viewer window (beside the game, never takes focus), with quad and cylinder UI layers | Works |
| Mouse/keyboard head control while the game keeps focus | Works |
| Varjo quad views (inner views composited into the viewer with an outline) | Works |
| Emulated eye tracking: the cursor over the viewer is the gaze; the foveated inset follows it. Latency, noise, dropouts, saccades | Works |
| Headset presets (FOV, resolution, refresh rate, IPD, canting, quad-views sizes), settings file and settings panel | Works |
| Inspection overlays: inset tint, flicker and difference views, magnifier, gaze reticle | Works |
| Capture, performance HUD | Planned |

## Using it

PhantomHMD is not installed system-wide. Point an app at it with the `XR_RUNTIME_JSON` environment variable:

```
set XR_RUNTIME_JSON=<path>\bin\x64\Release\phantomhmd-openxr.json
```

For Steam games, which can relaunch themselves through Steam and lose the variable, use a small wrapper `.cmd` that sets the variable and then runs `start "" /wait %*`. Put it in the game's launch options as `"<path>\xr-launch.cmd" %command%`.

The log is written to `%LOCALAPPDATA%\PhantomHMD\OpenXR.log`.

## Controls

The game keeps the keyboard focus; these keys are read with low-level hooks.

| Key | Action |
|---|---|
| Hold **Right Ctrl**, **Left Ctrl** or **Mouse Back** | Look: the mouse turns the head (the game doesn't see the mouse meanwhile). Left Ctrl only works while the game has the focus (so Ctrl shortcuts keep working elsewhere), and the game then never sees it; turn it off with `look_left_ctrl` if the game needs Left Ctrl |
| While looking: **W/S, A/D, E/Q** | Move forward/back, left/right, up/down (also Numpad 8/2, 4/6, 9/3) |
| While looking: **R** | Recentre (also Numpad 5) |
| While looking: **O** | Show/hide the outline of the quad-views inset |
| While looking: **G** | Gaze source: cursor → random saccades → saccade pattern |
| While looking: **L** | Gaze lost on/off (the app gets no gaze; the inset goes back to the centre) |
| While looking: **C** | Hold the gaze where it is on/off (no saccades, latency, noise or dropouts while held) |
| While looking: **T** | Gaze latency: 0 → 20 → 50 → 100 → 200 ms |
| While looking: **N** | Gaze noise: 0 → 0.5 → 1 → 2 → 4° |
| While looking: **B** | Random gaze dropouts on/off |
| While looking: **I** | Inset view: normal → tint → flicker → difference (see *Inspection* below) |
| While looking: **M** | Magnifier: off → 2× → 4× → 8× (holds the gaze while on) |
| While looking: **V** | Gaze reticle on/off |
| While looking: **P** | Show/hide the settings panel (also the viewer's window menu: *Settings panel*) |

**Gaze:** the cursor over an eye pane of the viewer is where the eyes look. Outside the panes, and while looking, the gaze holds its last position. A held gaze (C, or the magnifier) stays where it was until released; lock to the centre is in the settings panel. The gaze state is shown in the viewer's title. The gaze drives `XR_EXT_eye_gaze_interaction`, the `COMBINED_EYE_VARJO` space and the foveated inset.

**Inspection:** tools for finding where a quad views app renders its inner (focus) views differently from its outer (context) views. They are drawn in the viewer only; the app never sees them.
- *Tint* colours the inset, so its area shows even where it blends in.
- *Flicker* alternates between the composited image and the outer view alone, so whatever the inner views render differently (exposure, detail level, shadows, anti-aliasing) flickers.
- *Difference* shows `|inner − outer|` times a gain inside the inset (and the outer view dimmed around it). The two are compared at the outer view's resolution, so the inner view's extra sharpness alone doesn't show.
- The *magnifier* is a point-sampled loupe at the cursor. While it is on, the gaze is held, so the inset stays put and the cursor moves only the loupe (to look at another gaze direction, turn it off, move, and turn it on again). In a quad views session it reads the composited image (which has the inner views' pixel density), so 4× means 4 viewer pixels per image pixel. It can show the nearest point of the inset's edge instead of the area under the cursor.
- The *gaze reticle* marks the emulated gaze on each eye pane.

Tint, flicker and difference need quad views; the magnifier and the reticle work in stereo too.

**Settings panel:** a separate always-on-top window that never takes the focus from the game, so it is mouse-only (no typing into fields). It shows the headset preset, eye tracking, head and inspection settings, and the hotkeys. Changes made in the panel apply at once and are saved, except the preset, which applies the next time the app starts VR. Changes made with the hotkeys are not saved.

## Settings

Settings are kept in `%LOCALAPPDATA%\PhantomHMD\settings.json`, a flat JSON object. A setting that is not in the file is read from the DWORD value of the same name under `HKCU\SOFTWARE\PhantomHMD` (where earlier versions kept them), and otherwise takes its default. Most settings are read when a session starts.

| Key | Default | Meaning |
|---|---|---|
| `preset` | `PhantomHMD default` | Headset preset name (see below) |
| `look_sensitivity` | 150 | Head turn in millidegrees per pixel |
| `look_invert_y` | 0 | 1 inverts the pitch |
| `move_speed` | 500 | Head movement in mm/s |
| `look_left_ctrl` | 1 | 0 makes Left Ctrl an ordinary key (only Right Ctrl and Mouse Back look) |
| `gaze_enabled` | 1 | 0 reports no eye tracker |
| `gaze_rate` | 200 | Eye tracker rate in Hz |
| `gaze_latency` | 0 | Gaze latency in ms |
| `gaze_noise` | 0 | Gaze noise (standard deviation) in millidegrees |
| `gaze_dropout_rate` | 0 | Random dropouts per minute (B uses 6 when this is 0) |
| `gaze_dropout_duration` | 250 | Length of a dropout in ms |
| `gaze_outside` | 0 | Cursor outside the eye panes: 0 holds the gaze, 1 centres it, 2 loses it |
| `gaze_source` | 0 | 0 cursor, 1 random saccades, 2 saccade pattern |
| `gaze_saccade_range` | 20 | Saccade targets within ± this many degrees |
| `gaze_fixation` | 400 | Mean fixation time between saccades in ms |
| `inset_outline` | 1 | Outline the quad-views inset in the viewer |
| `inset_view` | 0 | 0 normal, 1 tint, 2 flicker, 3 difference |
| `inset_flicker_hz` | 2 | Flicker cycles per second |
| `inset_diff_gain` | 4 | Gain of the difference view |
| `magnifier` | 0 | 0 off, otherwise the zoom (2 to 8) |
| `magnifier_at_edge` | 0 | 1 magnifies the point of the inset's edge nearest the cursor |
| `gaze_reticle` | 1 | Show the gaze reticle |
| `viewer_left/top/right/bottom`, `panel_left/top/right/bottom` | | Viewer and panel placement in physical pixels; delete them to get the default again |

### Headset presets

A preset sets what the emulated headset reports: system name, vendor ID, per-eye FOV, resolution, refresh rate, IPD, canting, and the quad-views sizes. Built in: `PhantomHMD default` (±57.5°, 2496×2688 per eye, 72 Hz), `Varjo Aero-like`, `Varjo XR-4-like`, `Quest Pro-like`, `Generic 100 deg` and `Generic canted 10 deg`. The "-like" presets are approximations from published specs, not measured values.

Your own presets are JSON files in `%LOCALAPPDATA%\PhantomHMD\presets\`, one per file; an `example.json` is created there. Fields left out take the default preset's values:

```json
{
  "name": "Custom (example)",
  "description": "Shown in the settings panel.",
  "system_name": "PhantomHMD (custom)",
  "vendor_id": 0,
  "refresh_rate": 90,
  "resolution": [2200, 2200],
  "fov_left_eye": { "left": -52, "right": 45, "up": 48, "down": -50 },
  "ipd_mm": 63,
  "cant_deg": 0,
  "quad_views": {
    "outer_density": 0.5,
    "inner_density": 1.0,
    "inner_fov_fraction": 0.5,
    "inner_fov_fraction_foveated": 0.35
  }
}
```

`resolution` is per eye; FOV angles are in degrees (left and down negative). `fov_right_eye` can be given too; without it, the left eye's FOV is mirrored. `cant_deg` turns each eye's view outwards by that angle. In `quad_views`, the densities scale the recommended size of the outer and inner views, and the fractions set the inner views' FOV as a share of the outer FOV angle (fixed and foveated). Choose a preset with the panel or the `preset` key; it applies the next time the app starts VR. An unknown name falls back to the default preset (the log says so).

**OpenXR Toolkit breaks quad views** (it drops the inner views, and the app fails with `XR_ERROR_POSE_INVALID`). Disable it for quad-views testing, e.g. with `DISABLE_XR_APILAYER_MBUCCHIA_toolkit=1` in the wrapper.

## Test app

[`tools/quadtest`](tools/quadtest/README.md) is a small D3D12 app that renders Varjo quad views (or stereo, when the runtime has no quad views) with a grid, per-view colours and labels, so a runtime's handling of the inner views can be checked by eye. With `--mismatch` it renders the inner views deliberately wrong, to try out the inspection tools.

## Building

Visual Studio 2022 with the Windows SDK, after a recursive clone:

```
msbuild VirtualDesktop-OpenXR.sln -t:restore -p:RestorePackagesConfig=true
msbuild OVRNull\OVRNull.vcxproj -p:Configuration=Release -p:Platform=x64 -p:SolutionDir=<repo>\
msbuild virtualdesktop-openxr\virtualdesktop-openxr.vcxproj -p:Configuration=Release -p:Platform=x64 -p:SolutionDir=<repo>\
```

`SolutionDir` must use backslashes. The output goes to `bin\x64\Release\`: `phantomhmd-openxr.dll`, its manifest `phantomhmd-openxr.json`, and `LibOVRRT64_1.dll` (OVRNull).

PhantomHMD-specific changes to upstream files are guarded by `#ifdef PHANTOM_HMD`, so upstream changes can still be merged.

DISCLAIMER: This runtime is not conformant per Khronos standards and cannot use the OpenXR trademark or logo. It is distributed as-is, without any warranties or conditions of any kind. Use at your own risk.

## Credits and licence

MIT licence; see [LICENSE](LICENSE). The upstream copyright and notices are kept.

PhantomHMD is built on VirtualDesktop-OpenXR. Its contributors:

- Matthieu Bucchianeri
- Guy Godin (Virtual Desktop)
- Kyle Hendry (Virtual Desktop)

Additional contributions:

- Vladimir Dranyonkov (bug fixes, on original PimaxXR)
- Sarah Heinzen  (Accessibility project, sponsored by Microsoft)
- Jonas Holderman (Accessibility project, sponsored by Microsoft)
- Heather Kemp (Accessibility project, sponsored by Microsoft)
- Mathias Peter Nordskog (bug fixes)
- Pavel Skakov (bug fixes, on original PimaxXR)

If you find VDXR useful, consider supporting its author through [their GitHub sponsorship page](https://github.com/sponsors/mbucchia).
