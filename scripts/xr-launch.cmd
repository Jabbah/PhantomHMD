@echo off
rem PhantomHMD launch wrapper: runs a game with PhantomHMD as its OpenXR runtime.
rem Steam: set the game's launch options to  "<this folder>\xr-launch.cmd" %command%
rem (Install-SteamLaunchOption.ps1 does that). Anything else: xr-launch.cmd "<game.exe>" [arguments]
rem It uses the phantomhmd-openxr.json in this folder.
set "XR_RUNTIME_JSON=%~dp0phantomhmd-openxr.json"
rem OpenXR Toolkit breaks quad views (it drops the inner views). Remove this line to keep it.
set "DISABLE_XR_APILAYER_MBUCCHIA_toolkit=1"
rem Quad-Views-Foveated adds quad views to other runtimes; PhantomHMD has its own, so the layer only gets in the way.
set "DISABLE_XR_APILAYER_MBUCCHIA_quad_views_foveated=1"
start "" /wait %*
