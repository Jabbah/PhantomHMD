#pragma once

#define RUNTIME_PRETTY_NAME "PhantomHMD"
#define BACKEND_PRETTY_NAME "OVRNull"
#define REG_PREFIX "PhantomHMD"
#define LOG_FOLDER L"PhantomHMD"

#define HAS_INVISIBLE_MODE
#define HAS_CYLINDER_LAYERS
#define HAS_EYE_TRACKING

// PhantomHMD: hand, face and body tracking are not advertised (no data source).

// Virtual Desktop does not use the depth buffer for anything at this time.
#define IGNORE_DEPTH_SUBMISSION
