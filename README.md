# PhantomHMD

PhantomHMD is a desktop OpenXR runtime for testing VR apps without wearing a headset. It pretends to be a headset and shows the rendered views in a window on your desktop; mouse and keyboard stand in for head and eye tracking.

The main goal is testing **Varjo quad views** (`XR_VARJO_quad_views` + `XR_VARJO_foveated_rendering`) with an emulated, mouse-driven eye gaze, on machines that have no eye-tracked headset.

PhantomHMD is a fork of [mbucchia/VirtualDesktop-OpenXR](https://github.com/mbucchia/VirtualDesktop-OpenXR) (VDXR) by Matthieu Bucchianeri, and builds on its `OVRNull` fake headset backend. It is not affiliated with or endorsed by Virtual Desktop, Inc. or the upstream author.

## Features

- Runs OpenXR apps (D3D11, D3D12, Vulkan, OpenGL) on an emulated headset, independent of Virtual Desktop and of any real headset.
- A viewer window beside the game that never takes the focus from it, with the quad and cylinder UI layers. It shows both eyes side by side or stacked, or one eye, and zooms in.
- Mouse and keyboard head control while the game keeps the focus.
- UI mode: point and click at the game's VR menus in the viewer.
- Varjo quad views: the inner views are composited into the viewer, with an outline.
- Emulated eye tracking: the cursor over the viewer is the gaze, and the foveated inset follows it. Latency, noise, dropouts, generated saccades and scripted gaze paths that replay the same way every time.
- Headset presets (FOV, resolution, refresh rate, IPD, canting, quad-views sizes), a settings file and a settings panel.
- Inspection overlays: inset tint, flicker and difference views, magnifier, gaze reticle.
- Capture (each view at native resolution, composited images, viewer, metadata, frame timing) and a performance HUD.
- Configurable hotkeys.

## Install

You need Windows 10 or 11 (64-bit) and a GPU with up-to-date drivers (PhantomHMD uses D3D11 and needs `vulkan-1.dll`, which the GPU drivers install). Nothing else: no headset, no SteamVR, no Visual C++ redistributable.

1. Download `PhantomHMD-<version>.zip` from the [releases page](https://github.com/Jabbah/PhantomHMD/releases).
2. Before extracting it, right-click the zip, open *Properties*, tick *Unblock* and click *OK*. Otherwise Windows marks every file as downloaded, and PowerShell refuses to run the Steam helper script.
3. Extract it anywhere, eg: `C:\Tools\PhantomHMD-<version>`. Nothing is installed: PhantomHMD is not registered as the system's OpenXR runtime, and an app only uses it when it is started through the wrapper (below). Your normal headset runtime stays the default.

To check that it works, run the test app through the wrapper from a command prompt in that folder:

```
xr-launch.cmd quadtest\quadtest.exe
```

The PhantomHMD viewer opens with a grid in four colours (the outer and inner views of each eye), and the settings panel opens too. Close the quadtest console window to stop it.

To remove PhantomHMD, take the wrapper out of any games you set it up for (see below), then delete the folder. Settings and logs are in `%LOCALAPPDATA%\PhantomHMD`; captures are in `Pictures\PhantomHMD`.

## Running a game

An app uses PhantomHMD when the `XR_RUNTIME_JSON` environment variable points at `phantomhmd-openxr.json`. `xr-launch.cmd` sets it (and turns OpenXR Toolkit off, which breaks quad views), then runs the command it is given.

The game must use OpenXR. Games that only use SteamVR's OpenVR or the Oculus SDK don't see PhantomHMD. Start the game in its VR mode, the same way as with a headset (eg: a `-vr` argument or an in-game setting).

### Steam games

Steam games often restart themselves through Steam, which loses the variable, so the wrapper goes in the game's **launch options**:

```
"C:\Tools\PhantomHMD-<version>\xr-launch.cmd" %command%
```

`Install-SteamLaunchOption.ps1` sets this for you. Steam must not be running (exit it from its menu: *Steam > Exit*), as Steam writes its own copy of the launch options back when it exits. Open PowerShell in the PhantomHMD folder:

```powershell
.\Install-SteamLaunchOption.ps1 -List                          # installed games and their launch options
.\Install-SteamLaunchOption.ps1 -Game "My Game"                # set the launch options
.\Install-SteamLaunchOption.ps1 -Game "My Game" -Arguments -vr # with an argument for the game
.\Install-SteamLaunchOption.ps1 -Game "My Game" -Remove        # take the wrapper out again
.\Install-SteamLaunchOption.ps1 -Game "My Game" -Print         # only print the line to paste
```

`-Game` takes the name as Steam shows it, or a part of it; `-AppId` takes the app ID instead. Launch options the game already has are kept. Steam's `localconfig.vdf` is backed up next to it before each change. With `-Print`, nothing is changed and Steam can stay open: paste the printed line into the game's *Properties > General > Launch options*.

If PowerShell says running scripts is disabled, run it as `powershell -ExecutionPolicy Bypass -File .\Install-SteamLaunchOption.ps1 -Game "My Game"`.

If you move the PhantomHMD folder, run the helper again (the launch options hold its path).

### Other games

Run the game's executable through the wrapper, with its arguments:

```
"C:\Tools\PhantomHMD-<version>\xr-launch.cmd" "C:\Games\MyGame\MyGame.exe" -vr
```

Or set `XR_RUNTIME_JSON` to the full path of `phantomhmd-openxr.json` yourself, in whatever starts the game. The wrapper's lines are a template.

## Using it

When the game starts VR, the **viewer** opens: each eye's view side by side, in a window that stays on top and never takes the focus, so the game keeps the keyboard and mouse. Move and resize it to any shape you like (the eyes are fitted in it, with black bars), or maximize it; its place is remembered. It has no taskbar button. When it opens, the game gets the keyboard focus if it doesn't have it (a game started from Steam sometimes doesn't, so Escape and the other keys wouldn't reach it), and so does a click on the viewer (or moving it). While the game doesn't have the keyboard focus, the viewer shows a warning in its top left corner. The **settings panel** opens too (the first time, and after that if it was open when the game last closed VR). It is mouse-only: click and drag, there is no typing.

**Looking around:** hold **Right Ctrl** or **Mouse Back** (the mouse's side button) and move the mouse to turn the head. While you hold it, the game doesn't see the mouse, and the letter keys below act on PhantomHMD instead of the game.

**Eye gaze:** the cursor over an eye of the viewer is where the eyes look; the foveated inset follows it. Outside the viewer, and while looking around, the gaze stays where it was.

**Layout and zoom:** **Y** while looking switches the viewer between both eyes side by side, both eyes stacked, the left eye and the right eye, fitted in the window as it is. **=** and **-** while looking (or the mouse wheel while looking) zoom in and out, up to 8×, and **0** resets. They are in the viewer's window menu and the panel too, and are remembered. See *Viewer layout and zoom* below.

**Menus (UI mode):** the mouse over the viewer drives the game's VR menus: point at a menu in the viewer and click or scroll. It is on by default; **U** while looking (or the viewer's window menu, or the panel) turns it off and on, and the choice is remembered. See *UI mode* below.

The viewer's title shows the frame rate, the gaze state, and the layout and zoom when they aren't the default. Its window menu (right-click its title bar) opens the settings panel, takes a capture, turns the performance HUD and UI mode on or off, and sets the layout and zoom. The log is `%LOCALAPPDATA%\PhantomHMD\OpenXR.log`.

## Hotkeys

The game keeps the keyboard focus, so PhantomHMD reads these keys with low-level hooks. These are the defaults; they can be changed (see below).

| Key | Action |
|---|---|
| Hold **Right Ctrl** or **Mouse Back** | Look: the mouse turns the head (the game doesn't see the mouse meanwhile). With *Left Ctrl looks too* in the panel (`look_left_ctrl`), Left Ctrl looks too, but only while the game has the focus (so Ctrl shortcuts keep working elsewhere), and the game then never sees it |
| **Numpad 8/2, 4/6, 9/3** | Move forward/back, left/right, up/down |
| **Numpad 5** | Recentre |
| While looking: **W/S, A/D, E/Q** | Move forward/back, left/right, up/down |
| While looking: **R** | Recentre |
| While looking: **O** | Show/hide the outline of the quad-views inset |
| While looking: **P** | Show/hide the settings panel (also the viewer's window menu) |
| While looking: **X** | Capture the next frame (also the panel, and the viewer's window menu) |
| While looking: **H** | Performance HUD on/off (also the panel, and the viewer's window menu) |
| While looking: **I** | Inset view: normal → tint → flicker → difference (see *Inspection* below) |
| While looking: **M** | Magnifier: off → 2× → 4× → 8× (holds the gaze while on) |
| While looking: **V** | Gaze reticle on/off |
| While looking: **G** | Gaze source: cursor → random saccades → saccade pattern → script |
| While looking: **K** | Restart the saccade pattern or the gaze script from its first point (and reseed the noise and dropouts) |
| While looking: **L** | Gaze lost on/off (the app gets no gaze; the inset goes back to the centre) |
| While looking: **C** | Hold the gaze where it is on/off (no saccades, latency, noise or dropouts while held) |
| While looking: **T** | Gaze latency: 0 → 20 → 50 → 100 → 200 ms |
| While looking: **N** | Gaze noise: 0 → 0.5 → 1 → 2 → 4° |
| While looking: **B** | Random gaze dropouts on/off |
| While looking: **U** | UI mode on/off: the mouse over the viewer drives the game's menus (also the panel, and the viewer's window menu) |
| While looking: **Y** | Viewer layout: both eyes side by side → stacked → left eye → right eye |
| While looking: **=** / **-** / mouse wheel | Zoom the viewer in / out (2× every 4 steps, 1× to 8×) |
| While looking: **0** | Reset the viewer's zoom to 1× |

The look key and the any-time keys (Right Ctrl, the numpad keys and Mouse Back) never reach the game, or any other program, while a VR session runs on PhantomHMD. The while-looking keys only act while a look key is held, and reach the game normally the rest of the time.

**Changing the hotkeys:** in the settings panel's *Hotkeys* section, click the key next to an action and press the new key (Escape cancels); right-click removes the key; *Reset hotkeys to defaults* puts them all back. A key does one thing, so taking a key that another action had leaves that action without a key (the panel says which). The look mouse button can be Mouse Back, Mouse Forward, the middle button or none. The viewer's menu and the panel's help show the current keys.

Keys go by their place on the keyboard (scan codes), named as on a US keyboard: on an AZERTY keyboard, the default "W" (forward) is the Z key. The panel shows your layout's label next to a letter key's name when it differs. In `settings.json` the keys are names:

- letters and digits: `A` … `Z`, `0` … `9`;
- `F1` … `F24`, `Escape`, `Tab`, `CapsLock`, `Space`, `Enter`, `Backspace`, `Minus`, `Equals`, `LeftBracket`, `RightBracket`, `Semicolon`, `Apostrophe`, `Grave`, `Backslash`, `Comma`, `Period`, `Slash`, `IntlBackslash` (the extra key next to Left Shift on European keyboards);
- `LeftCtrl`, `RightCtrl`, `LeftShift`, `RightShift`, `LeftAlt`, `RightAlt`, `LeftWin`, `RightWin`, `Menu`;
- `Insert`, `Delete`, `Home`, `End`, `PageUp`, `PageDown`, `Up`, `Down`, `Left`, `Right`, `PrintScreen`, `ScrollLock`, `Pause`, `NumLock`;
- `Numpad0` … `Numpad9`, `NumpadAdd`, `NumpadSubtract`, `NumpadMultiply`, `NumpadDivide`, `NumpadDecimal`, `NumpadEnter`;
- `0x` and a hex scan code for any other key (`0x100` is added for extended keys), or `None`.

| Key in `settings.json` | Default | Action |
|---|---|---|
| `key_look` | `RightCtrl` | Look (held) |
| `key_look_button` | `MouseBack` | Look (held): `MouseBack`, `MouseForward`, `MouseMiddle` or `None` |
| `key_forward_always`, `key_back_always`, `key_left_always`, `key_right_always`, `key_up_always`, `key_down_always` | `Numpad8`, `Numpad2`, `Numpad4`, `Numpad6`, `Numpad9`, `Numpad3` | Move, at any time |
| `key_recentre_always` | `Numpad5` | Recentre, at any time |
| `key_forward`, `key_back`, `key_left`, `key_right`, `key_up`, `key_down` | `W`, `S`, `A`, `D`, `E`, `Q` | Move, while looking |
| `key_recentre` | `R` | Recentre, while looking |
| `key_inset_outline`, `key_settings_panel`, `key_capture`, `key_perf_hud` | `O`, `P`, `X`, `H` | While looking |
| `key_inset_view`, `key_magnifier`, `key_gaze_reticle` | `I`, `M`, `V` | While looking |
| `key_gaze_source`, `key_gaze_lost`, `key_gaze_hold`, `key_gaze_latency`, `key_gaze_noise`, `key_gaze_dropouts`, `key_gaze_restart` | `G`, `L`, `C`, `T`, `N`, `B`, `K` | While looking |
| `key_ui_mode` | `U` | While looking |
| `key_viewer_layout`, `key_zoom_in`, `key_zoom_out`, `key_zoom_reset` | `Y`, `Equals`, `Minus`, `0` | While looking |

If two keys in `settings.json` are the same, the first in this table keeps it and the log says so. An unknown name keeps the default.

## Features in detail

**Gaze:** the cursor over an eye pane of the viewer is where the eyes look. Outside the panes, and while looking, the gaze holds its last position. A held gaze (C, or the magnifier) stays where it was until released; lock to the centre is in the settings panel. The gaze state is shown in the viewer's title. The gaze drives `XR_EXT_eye_gaze_interaction`, the `COMBINED_EYE_VARJO` space and the foveated inset.

**Gaze scripts:** with the *script* source, the gaze replays a file of points and timings, the same way every time, so runs can be compared (captures, frame timings, settings). Scripts are `.json` files in `%LOCALAPPDATA%\PhantomHMD\gaze_scripts` (pick one in the settings panel; `example.json` is written there the first time):

```json
{
  "loop": true,
  "points": [
    {"x": 0, "y": 0, "fixation_ms": 1000},
    {"x": -25, "y": 0, "fixation_ms": 500},
    {"x": 15, "y": 10, "fixation_ms": 300, "saccade_ms": 0},
    {"x": 0, "y": 0, "fixation_ms": 150, "lost": true}
  ]
}
```

- `x` is degrees to the right and `y` degrees up from the centre of the view. `fixation_ms` is how long the gaze stays on the point.
- `saccade_ms` (optional) is how long the saccade to the point takes. Left out, it follows the main sequence (21 ms + 2.2 ms per degree, with a minimum-jerk profile, like the generated saccades); 0 jumps.
- `lost` (optional) loses the gaze while it is on the point (eg: a blink).
- `loop` (default true) starts again after the last point; otherwise the gaze stays on the last point.

The gaze starts on the first point when the session starts, when the script is picked, and with K (or *Restart* in the panel), so press K at the moment the run should start. The script keeps its own clock: holding the gaze (C, the magnifier) pauses what the app sees, not the script. The panel shows the current point and pass, and captures record them in `metadata.json`. For noise, dropouts and random saccades that repeat too, set a seed (`gaze_seed`).

**Inspection:** tools for finding where a quad views app renders its inner (focus) views differently from its outer (context) views. They are drawn in the viewer only; the app never sees them.
- *Tint* colours the inset, so its area shows even where it blends in.
- *Flicker* alternates between the composited image and the outer view alone, so whatever the inner views render differently (exposure, detail level, shadows, anti-aliasing) flickers.
- *Difference* shows `|inner − outer|` times a gain inside the inset (and the outer view dimmed around it). The two are compared at the outer view's resolution, so the inner view's extra sharpness alone doesn't show.
- The *magnifier* is a point-sampled loupe at the cursor. While it is on, the gaze is held, so the inset stays put and the cursor moves only the loupe (to look at another gaze direction, turn it off, move, and turn it on again). In a quad views session it reads the composited image (which has the inner views' pixel density), so 4× means 4 viewer pixels per image pixel. It can show the nearest point of the inset's edge instead of the area under the cursor.
- The *gaze reticle* marks the emulated gaze on each eye pane.

Tint, flicker and difference need quad views; the magnifier and the reticle work in stereo too.

**Capture:** X saves the next frame to a new folder (`<date>_<time>_<app>`) under `capture_folder`:
- `view<N>-<role>.png`: each projection view the app submitted, at its native resolution (the view's `imageRect`). 8-bit formats are saved as PNG with the stored values (sRGB-encoded for sRGB formats). Other formats (16-bit float, 11/10-bit float, 10-bit) are saved as DDS with the raw data, plus a `-preview.png` (float values clamped and sRGB-encoded).
- `composite-left.png`, `composite-right.png` (quad views): each eye's composited image as it goes to the viewer, with the outline and inset view if they are on.
- `viewer.png`: the viewer image with its overlays.
- `metadata.json`: the head pose, the gaze (raw, and after latency, noise and the rest) with the gaze settings, each view's FOV, pose, rect and swapchain (size, format, array slice), the preset, all settings, the app and engine names, the API layers loaded and the PhantomHMD version.
- `frametiming.csv`: the last `frame_timing_seconds` of frames, with the columns the HUD shows.

The images are copied on the GPU in the frame the capture is taken and written by a background thread, so the game doesn't stall. The HUD (or the panel) says when the folder is written.

**Performance HUD:** H shows frame timings in the viewer's top left corner, averaged over the last second, with a graph of the last 240 frame times (red: missed frames; the grey line is the refresh period):
- frame rate, the pacer's rate (the preset's refresh rate), and missed frames (frames over 1.5 refresh periods);
- the frame time; time blocked in `xrWaitFrame`; the app's time from `xrWaitFrame` to `xrBeginFrame` and from `xrBeginFrame` to `xrEndFrame`; PhantomHMD's time in `xrEndFrame` (CPU) and its compositing work before OVRNull (GPU);
- the pixels the app renders per frame, and for quad views, what stereo views covering the outer FOV at the inner views' pixel density would take;
- the OpenXR API layers loaded. If OpenXR Toolkit or Quad-Views-Foveated is loaded, a warning shows (for 20 seconds after the session starts while the HUD is off).

**UI mode:** for games that draw their VR menus as a quad (or cylinder) layer showing the same UI as the game's desktop window. The game's largest quad or cylinder layer is taken to be its UI, with the window's client area mapped onto it edge to edge. With UI mode on, the cursor over an eye pane of the viewer is traced through that eye's view to the UI layer, and where it hits, the game is told its cursor is at the matching point of its window: its `GetCursorPos()` and `GetCursorInfo()` return that point, and mouse moves, clicks and the wheel are sent to its window there (the clicks don't reach the viewer). The game draws its own cursor on its UI, so it shows up under the pointer in the viewer, which shows a cross. Below or beside the UI, the game's cursor stays where it last was and clicks do nothing; outside the viewer, the mouse works as usual. The gaze keeps following the cursor. UI mode is on by default and remembered between sessions (`ui_mode` in `settings.json`, 1 or 0); the viewer's title shows when it is on and whether the cursor is on the UI. It assumes the normal inset view (not the magnifier).

**Viewer layout and zoom:** the viewer shows both eyes side by side (the default), both eyes stacked (left above right), or one eye. The window can be any size and shape: at 1× the eye panes fill as much of it as they can at the eyes' own aspect ratio, centred, with black bars around them. Zoomed in, each eye's view is enlarged about its centre, and its pane grows into the black bars (up to its share of the window, or the edges of the eye's image), so a wide window shows a wider zoomed view: the mirror image is then drawn at a higher resolution (up to the eye's own, or the composited image's in a quad views session), so it stays sharp, and filtered into the window. Unlike the magnifier, which is a loupe at the cursor, zoom changes the whole pane, and everything that works from the viewer follows it: the gaze under the cursor, UI mode, the gaze reticle and the magnifier. Captures record the layout and zoom in `metadata.json`, and `viewer.png` is what the viewer showed.

**Settings panel:** a separate always-on-top window that never takes the focus from the game, so it is mouse-only (no typing into fields). It stays above the viewer, also when the viewer is maximized. With *Dock in the viewer* (at its top), it sits inside the viewer along its right edge instead, moving, resizing and minimizing with it; *Collapse >* shrinks it to a small tab in the viewer's top right corner, and a click on the tab (or P) brings it back. It shows the headset preset, eye tracking, head, viewer, inspection, performance and capture settings, and the hotkeys. Changes made in the panel and with the hotkeys apply at once and are saved, except the preset, which applies the next time the app starts VR. Whether the panel is open is remembered for the next time.

## Settings

Settings are kept in `%LOCALAPPDATA%\PhantomHMD\settings.json`, a flat JSON object; the panel writes it, and it can be edited by hand while no game runs on PhantomHMD. A setting that is not in the file is read from the DWORD value of the same name under `HKCU\SOFTWARE\PhantomHMD` (where earlier versions kept them), and otherwise takes its default. Most settings are read when a session starts. The hotkeys are listed above.

| Key | Default | Meaning |
|---|---|---|
| `preset` | `PhantomHMD default` | Headset preset name (see below) |
| `look_sensitivity` | 150 | Head turn in millidegrees per pixel |
| `look_invert_y` | 0 | 1 inverts the pitch |
| `move_speed` | 500 | Head movement in mm/s |
| `look_left_ctrl` | 0 | 1 makes Left Ctrl a look key too, while the game has the focus |
| `gaze_enabled` | 1 | 0 reports no eye tracker |
| `gaze_rate` | 200 | Eye tracker rate in Hz |
| `gaze_latency` | 0 | Gaze latency in ms |
| `gaze_noise` | 0 | Gaze noise (standard deviation) in millidegrees |
| `gaze_dropout_rate` | 0 | Random dropouts per minute (B uses 6 when this is 0) |
| `gaze_dropout_duration` | 250 | Length of a dropout in ms |
| `gaze_outside` | 0 | Cursor outside the eye panes: 0 holds the gaze, 1 centres it, 2 loses it |
| `gaze_source` | 0 | 0 cursor, 1 random saccades, 2 saccade pattern, 3 script |
| `gaze_saccade_range` | 20 | Saccade targets within ± this many degrees |
| `gaze_fixation` | 400 | Mean fixation time between saccades in ms |
| `gaze_script` | `example.json` | The gaze script: a file name in `gaze_scripts`, or an absolute path |
| `gaze_seed` | 0 | Seed for the noise, dropouts and random saccades (they repeat from each restart); 0 is different every time |
| `inset_outline` | 1 | Outline the quad-views inset in the viewer |
| `inset_view` | 0 | 0 normal, 1 tint, 2 flicker, 3 difference |
| `inset_flicker_hz` | 2 | Flicker cycles per second |
| `inset_diff_gain` | 4 | Gain of the difference view |
| `magnifier` | 0 | 0 off, otherwise the zoom (2 to 8) |
| `magnifier_at_edge` | 0 | 1 magnifies the point of the inset's edge nearest the cursor |
| `gaze_reticle` | 1 | Show the gaze reticle |
| `perf_hud` | 0 | Show the performance HUD |
| `capture_folder` | `Pictures\PhantomHMD` | Where captures go |
| `frame_timing_seconds` | 10 | Seconds of frame timings in a capture's `frametiming.csv` (1 to 60) |
| `panel_open` | 1 | Whether the settings panel opens when a session starts (kept up to date when it is opened or closed) |
| `panel_docked` | 0 | The settings panel is docked in the viewer (*Dock in the viewer*) |
| `panel_collapsed` | 0 | The docked panel is collapsed to a tab (kept up to date) |
| `viewer_focus_app` | 1 | Give the game the keyboard focus when the viewer opens and when the viewer is clicked or moved; 0 leaves the focus alone |
| `viewer_focus_warning` | 1 | Show a warning in the viewer while the game doesn't have the keyboard focus; 0 hides it |
| `ui_mode` | 1 | UI mode: the mouse over the viewer drives the game's menus (kept up to date when it is turned on or off) |
| `viewer_layout` | `both` | What the viewer shows: `both` (side by side), `stacked`, `left` or `right` |
| `viewer_zoom` | 1 | The viewer's zoom, 1 to 8 |
| `viewer_maximized` | 0 | The viewer is maximized (kept up to date; its normal place is still in `viewer_left` and so on) |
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

## Caveats

- **OpenXR Toolkit breaks quad views:** it drops the inner views, and the app fails (eg: with `XR_ERROR_POSE_INVALID`). `xr-launch.cmd` turns it off with `DISABLE_XR_APILAYER_MBUCCHIA_toolkit=1`; delete that line to keep it for stereo testing. The HUD warns when it is loaded.
- **Quad-Views-Foveated is turned off too:** that layer adds quad views to headsets whose runtime lacks them, but PhantomHMD has its own, so the layer would only get between the app and PhantomHMD. `xr-launch.cmd` sets `DISABLE_XR_APILAYER_MBUCCHIA_quad_views_foveated=1`. The HUD warns when it is loaded. Other OpenXR API layers you have installed load as usual and are listed in the HUD.
- **The hooks see every key, in every program.** While a session runs on PhantomHMD, the look key, the look button and the any-time keys (by default Right Ctrl, Mouse Back and the numpad movement keys) are taken everywhere, not only in the game. Rebind them, or set them to `None`, if you need them elsewhere. Games that read input through GameInput, rather than window messages or Raw Input, still see the mouse while you look around.
- **Anti-cheat:** PhantomHMD runs inside the game's process (as every OpenXR runtime does) and uses low-level keyboard and mouse hooks and Detours (to filter Raw Input). In UI mode it also detours the game's cursor calls (`GetCursorPos`, `GetCursorInfo`, `SetCursorPos`, `TrackMouseEvent`). It has not been tested with anti-cheat systems; don't use it in online games that have one.
- **Not a real headset:** there is no headset compositor, reprojection or video encoder, so frame rates are higher than on a real headset and frame timings differ. PhantomHMD can't measure the app's GPU time (see the next point).
- **Frame timing HUD:** the "app GPU" figure is the GPU time between markers at `xrBeginFrame` and `xrEndFrame` on the app's queue, which can include idle time and miss work submitted elsewhere; use PresentMon or the game's own counters for real GPU timings. A GPU time that reads n/a was under a microsecond or not available.
- **The viewer can't take the focus**, so it can't take keyboard input either; the panel is mouse-only for the same reason.
- **UI mode only works with games that read the cursor position** (window messages or `GetCursorPos`). A game whose menu cursor moves by Raw Input or DirectInput mouse motion alone still moves it by the mouse's motion, not to where you point.
- **64-bit apps only** in the release zip.
- **Not signed:** Windows SmartScreen or your antivirus may warn about the unsigned DLLs and scripts.
- **Not conformant:** this runtime is not conformant per Khronos standards and cannot use the OpenXR trademark or logo. It is distributed as-is, without any warranties or conditions of any kind. Use at your own risk.

## Test app

[`tools/quadtest`](tools/quadtest/README.md) is a small D3D12 app that renders Varjo quad views (or stereo, when the runtime has no quad views) with a grid, per-view colours and labels, so a runtime's handling of the inner views can be checked by eye. With `--mismatch` it renders the inner views deliberately wrong, to try out the inspection tools. It is in the release zip, in `quadtest\`.

## Building

Visual Studio 2022 (or its Build Tools) with the C++ desktop workload and the Windows SDK, after a recursive clone (`git clone --recursive`). In PowerShell:

```
.\scripts\Build-Release.ps1
```

builds OVRNull, the runtime and quadtest (Release x64) and packages `dist\PhantomHMD-<version>.zip`. The build output goes to `bin\x64\Release\` (`phantomhmd-openxr.dll`, its manifest `phantomhmd-openxr.json`, `LibOVRRT64_1.dll` (OVRNull), and copies of `xr-launch.cmd` and the Steam helper), so `bin\x64\Release\xr-launch.cmd` runs a game on a fresh build. To build only the runtime:

```
msbuild VirtualDesktop-OpenXR.sln -t:restore -p:RestorePackagesConfig=true
msbuild OVRNull\OVRNull.vcxproj -p:Configuration=Release -p:Platform=x64 -p:SolutionDir=<repo>\
msbuild virtualdesktop-openxr\virtualdesktop-openxr.vcxproj -p:Configuration=Release -p:Platform=x64 -p:SolutionDir=<repo>\
```

`SolutionDir` must use backslashes and end with one. The build stamps the version and commit into `virtualdesktop-openxr\version.h` and `resource.rc`; don't commit those changes.

GitHub Actions builds the zip on every push and pull request to `main` (download it from the run's artifacts). Pushing a tag `v<version>` (eg: `v1.2.0`) also makes a draft release with the zip, to check and publish by hand.

PhantomHMD-specific changes to upstream files are guarded by `#ifdef PHANTOM_HMD`, so upstream changes can still be merged.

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
