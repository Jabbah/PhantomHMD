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
| Varjo quad views (fixed, centred inset; inner views composited into the viewer with an outline) | Works |
| Emulated foveated gaze | Planned |
| Inspection overlays, capture, performance HUD | Planned |

## Using it

PhantomHMD is not installed system-wide. Point an app at it with the `XR_RUNTIME_JSON` environment variable:

```
set XR_RUNTIME_JSON=<path>\bin\x64\Release\phantomhmd-openxr.json
```

For Steam games, which can relaunch themselves through Steam and lose the variable, use a small wrapper `.cmd` that sets the variable and then runs `start "" /wait %*`. Put it in the game's launch options as `"<path>\xr-launch.cmd" %command%`.

The log is written to `%LOCALAPPDATA%\PhantomHMD\OpenXR.log`.

## Test app

[`tools/quadtest`](tools/quadtest/README.md) is a small D3D12 app that renders Varjo quad views (or stereo, when the runtime has no quad views) with a grid, per-view colours and labels, so a runtime's handling of the inner views can be checked by eye.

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
