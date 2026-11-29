# quadtest

A small D3D12 OpenXR app for checking **Varjo quad views** (`XR_VARJO_quad_views` + `XR_VARJO_foveated_rendering`) on any runtime: PhantomHMD, a Varjo headset, or a stereo runtime with a quad-views layer.

It uses quad views when the runtime offers them, with foveated rendering when the system supports it, and falls back to stereo otherwise.

## What it draws

Each view is ray-cast from its own pose and FOV in a pixel shader. The same world therefore comes out of every view exactly, and an inner view placed wrongly by the runtime shows up as broken lines at the edge of the inset.

- **Sky:** latitude/longitude lines (thin every 2°, bright every 10°, yellow for the horizon and straight ahead) over a 10° checkerboard. The checkerboard is tinted with the view's colour: 0 red, 1 green, 2 blue, 3 amber.
- **Floor:** 1.6 m below the start position, with lines every 1 m and 0.25 m, and a soft round shadow 2.5 m ahead.
- Lines thinner than a pixel are drawn one pixel wide and dimmed to their coverage, so a view's resolution doesn't change how much line there is in an area (outer and inner views then match once filtered to the same resolution).
- **Clock hand:** straight ahead on the horizon, turning once every 4 s. If the runtime pairs inner and outer views from different frames, the hand breaks at the seam.
- **Per view, in image space:**
  - a border in the view's colour;
  - a label with the view index, name, resolution and mode;
  - a 6-digit frame counter.
- **Layers on top:**
  - a world-locked quad (red/yellow, with a transparent band and a 50% white strip);
  - a head-locked quad (green, lower left);
  - a cylinder (blue/cyan, above the horizon), when the runtime supports `XR_KHR_composition_layer_cylinder`.

The console prints:
- at startup: the runtime, the extensions, the system, the view configurations and each view's recommended size (foveated and not);
- every second: the frame rate and each view's FOV and position;
- with foveated rendering: the gaze from the `COMBINED_EYE_VARJO` space.

## Build and run

```
tools\quadtest\build.cmd
set XR_RUNTIME_JSON=<repo>\bin\x64\Release\phantomhmd-openxr.json
tools\quadtest\bin\quadtest.exe
```

`build.cmd` uses the OpenXR headers and loader from `external\` and writes to `tools\quadtest\bin\`. Leave out `XR_RUNTIME_JSON` to run on the system's active runtime.

| Option | Effect |
|---|---|
| `--seconds N` | Exit after N seconds (default: run until Ctrl+C or the runtime ends the session) |
| `--stereo` | Don't enable the Varjo extensions; render stereo |
| `--no-foveated` | Quad views with the fixed (non-foveated) inner FOV |
| `--no-layers` | Projection layer only |
| `--no-tint` | Don't tint the checkerboard per view |
| `--debug` | Enable the D3D12 debug layer and print its warnings and errors |
| `--atlas` | Render each left/right pair of views side by side in one swapchain (each view's `imageRect` is half of it), instead of one swapchain per view |
| `--float` | Use `R16G16B16A16_FLOAT` swapchains (linear values, as HDR renderers use) instead of 8-bit sRGB |
| `--trace-inset` | Print the left inner view's centre (degrees) with a QPC timestamp each time it moves, to measure gaze latency |
| `--ui` | Act like a game whose desktop UI is mirrored into VR, to check a runtime's UI mode: a 960x540 window whose client area is the image of a 1920x1080 world-locked quad 1 m ahead (1.0 x 0.5625 m, a grid of tenths). The console prints the mouse messages the window gets (`ui: ...`, in client pixels) and, when it changes, where `GetCursorPos()` puts the cursor in its client area |
| `--mismatch <list>` | Render the inner views deliberately different from the outer ones, to check inspection tools. Comma-separated: `exposure` (12% brighter), `shift` (turned 0.2° left), `lod` (minor lines every 1° instead of 2°), `lag` (clock hand 100 ms behind), `shadow` (floor shadow moved 0.15 m), or `all` |

`Test-QuadTest.ps1 [-Seconds 8] [-Out quadtest.png] [-QuadArgs '--no-layers']` runs it on this repo's PhantomHMD build and saves a capture of the viewer window to `bin\`.

These scripts check PhantomHMD's emulated gaze. The first two move the cursor and press Right Ctrl, so leave the mouse and keyboard alone while they run. They expect the default hotkeys:
- `Test-Gaze.ps1`: moves the cursor over the eye panes and sends the gaze keys (loss, hold, noise, saccades) and the magnifier key (which holds the gaze), then prints the inner FOVs and the gaze once a second next to what was done when. It saves captures to `bin\gaze-left.png` and `bin\gaze-right.png`.
- `Test-GazeLatency.ps1`: measures how long the inset takes to follow a cursor move, with no added latency and with 200 ms, then counts random dropouts (it sets `gaze_dropout_rate` to 60 for the run and restores it).
- `Test-GazeScript.ps1`: runs a gaze script twice with the same seed and compares when the inset arrives at each point (they should match to within a frame), then checks `example.json` and a missing script. No input is sent.

`Test-Hotkeys.ps1` checks the configurable hotkeys: with `key_look = RightShift` and `key_gaze_source = F` in `settings.json`, Right Shift + F should cycle the gaze source while G and Right Ctrl do nothing, and a clash between two keys should be logged. Then it checks that the settings panel opens at the start of a session when `panel_open` is missing, and stays closed with `panel_open = 0`. It presses keys, so leave the keyboard alone while it runs.

`Test-Inspection.ps1 [-Cases 'tint','diff-all'] [-Seconds 5]` checks PhantomHMD's inspection overlays: it runs quadtest once per case (normal, tint, difference with and without mismatches, flicker, the magnifier at the cursor and at the inset edge, the reticle, the magnifier in stereo), with the overlay selected through `settings.json` (restored afterwards), and saves a capture of the viewer per case to `bin\inspect-<case>.png`. It moves the cursor, so leave the mouse alone while it runs.

`Test-Capture.ps1 [-Cases 'quad','stereo'] [-Seconds 9]` checks PhantomHMD's capture and performance HUD: it runs quadtest once per case (quad views, stereo, `--atlas`, `--float`) with the HUD on, presses Right Ctrl+X, saves the viewer to `bin\capture-hud-<case>.png`, and checks the capture folder (`bin\captures\<case>`): every file `metadata.json` names exists, each view image has its `imageRect`'s size, and `frametiming.csv` has frames. The `d3d11` case runs hello_xr with D3D11 instead, if it is built beside the repo (see PLAN.md). It sets `capture_folder` and `perf_hud` in `settings.json` and restores the file afterwards. It presses keys, so leave the keyboard alone while it runs.

`Test-UiMode.ps1` checks PhantomHMD's UI mode with `--ui`: starting with `ui_mode` unset (on by default), it points at the UI through both eye panes, turns UI mode off and on (Right Ctrl+U), clicks and scrolls, moves below the UI and out of the viewer, and turns UI mode off, then prints what the window got next to what was expected and the `ui_mode` saved (restoring `settings.json` afterwards). It moves the mouse and presses keys, so leave both alone while it runs.

`Test-Focus.ps1` checks that PhantomHMD gives the app the keyboard focus, with `--ui --session-delay 3` (quadtest's window opens 3 s before its first frame, as a game that loads before VR): a form the script shows takes the foreground before the viewer opens; the viewer gives it to quadtest, leaves it with the form once the script switches back (user input), and gives it to quadtest again when the viewer is clicked. A second run with `viewer_focus_app` 0 leaves it with the form throughout. Screenshots of the viewer while the form has the focus (with the "No keyboard focus" warning) and after the click go to `-OutDir` (default `%TEMP%phantomhmd-focus`). It moves the mouse and clicks.

`Test-PanelDock.ps1 [-OutDir <folder>]` checks the settings panel docked in the viewer with `--ui`: the docked panel is a borderless window over the right edge of the viewer's client area, its full height and on top, and follows the viewer when it is maximized and restored; collapsed, it is a tab in the top right corner that a click expands (and `panel_collapsed` is saved); a floating panel over the viewer stays on top when the viewer is maximized. It saves screenshots to `-OutDir` and restores `settings.json`. It moves the mouse and clicks.

`Test-Maximize.ps1` checks maximizing PhantomHMD's viewer with `--ui`: the viewer has a maximize button and a hidden owner (so no taskbar button), double clicks on its title bar maximize and restore it (to the same place) while quadtest keeps the foreground, `viewer_maximized` is saved, and a second run starts maximized, again without taking the foreground. `settings.json` is restored afterwards. It moves the mouse and clicks, so leave both alone while it runs.

`Test-ViewerLayout.ps1 [-Cases 'both-1','stacked-2-wide']` checks PhantomHMD's viewer layouts and zoom with `--ui`: for each case (a layout, a zoom and optionally a `wide` or `tall` window, set in `settings.json`, which is restored afterwards) it works out where the letterboxed eye panes are, points at the UI through each one and prints what quadtest saw (the window's `GetCursorPos()` and the gaze) next to what that point should give, and saves the viewer to `bin\layout-<case>.png`. The `live` case changes the layout and zoom with the hotkeys while running (the window must keep its size), then resizes the window while zoomed in and saves `bin\layout-live-resized.png`. Test-UiMode, Test-Gaze and Test-Inspection expect the `both` layout at 1× in `settings.json`. It moves the mouse and presses keys, so leave both alone while it runs.

`Test-Presets.ps1 [-Presets 'name1','name2'] [-Seconds 3]` runs quadtest once per headset preset (all built-in ones, the example preset and an unknown name by default) and prints what the app saw (system name, view sizes, FOVs, frame rate) next to the runtime's log line for the preset. It selects each preset through `settings.json` and restores the file afterwards.

## Notes

- Implicit API layers can change what you see: OpenXR Toolkit hides cylinder layers, and a quad-views layer may add quad views to a stereo runtime. To rule a layer out, set its `disable_environment` variable (for OpenXR Toolkit: `DISABLE_XR_APILAYER_MBUCCHIA_toolkit=1`; for Quad-Views-Foveated: `DISABLE_XR_APILAYER_MBUCCHIA_quad_views_foveated=1`). The `Test-*.ps1` scripts turn both off.
- Every view has its own swapchain, sized from the recommended size, or with `--atlas` one swapchain per pair of views. Array swapchains aren't covered.
