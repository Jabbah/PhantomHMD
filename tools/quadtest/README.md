# quadtest

A small D3D12 OpenXR app for checking **Varjo quad views** (`XR_VARJO_quad_views` + `XR_VARJO_foveated_rendering`) on any runtime: PhantomHMD, a Varjo headset, or a stereo runtime with a quad-views layer.

It uses quad views when the runtime offers them, with foveated rendering when the system supports it, and falls back to stereo otherwise.

## What it draws

Each view is ray-cast from its own pose and FOV in a pixel shader. The same world therefore comes out of every view exactly, and an inner view placed wrongly by the runtime shows up as broken lines at the edge of the inset.

- **Sky:** latitude/longitude lines (thin every 2°, bright every 10°, yellow for the horizon and straight ahead) over a 10° checkerboard. The checkerboard is tinted with the view's colour: 0 red, 1 green, 2 blue, 3 amber.
- **Floor:** 1.6 m below the start position, with lines every 1 m and 0.25 m.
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
| `--trace-inset` | Print the left inner view's centre (degrees) with a QPC timestamp each time it moves, to measure gaze latency |

`Test-QuadTest.ps1 [-Seconds 8] [-Out quadtest.png] [-QuadArgs '--no-layers']` runs it on this repo's PhantomHMD build and saves a capture of the viewer window to `bin\`.

Two scripts check PhantomHMD's emulated gaze. Both move the cursor and press Right Ctrl, so leave the mouse and keyboard alone while they run:
- `Test-Gaze.ps1`: moves the cursor over the eye panes and sends the gaze keys (loss, centre lock, noise, saccades), then prints the inner FOVs and the gaze once a second next to what was done when. It saves captures to `bin\gaze-left.png` and `bin\gaze-right.png`.
- `Test-GazeLatency.ps1`: measures how long the inset takes to follow a cursor move, with no added latency and with 200 ms, then counts random dropouts (it sets `gaze_dropout_rate` to 60 for the run and restores it).

`Test-Presets.ps1 [-Presets 'name1','name2'] [-Seconds 3]` runs quadtest once per headset preset (all built-in ones, the example preset and an unknown name by default) and prints what the app saw (system name, view sizes, FOVs, frame rate) next to the runtime's log line for the preset. It selects each preset through `settings.json` and restores the file afterwards.

## Notes

- Implicit API layers can change what you see: OpenXR Toolkit hides cylinder layers, and a quad-views layer may add quad views to a stereo runtime. To rule a layer out, set its `disable_environment` variable (for OpenXR Toolkit: `DISABLE_XR_APILAYER_MBUCCHIA_toolkit=1`).
- Every view has its own swapchain, sized from the recommended size. Array swapchains and atlases aren't covered.
