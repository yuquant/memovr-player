#pragma once

#include <jni.h>
#include <string>

struct Options {
    std::string GraphicsPlugin{"OpenGLES"};

    std::string FormFactor{"Hmd"};

    std::string ViewConfiguration{"Stereo"};

    std::string EnvironmentBlendMode{"Opaque"};

    std::string AppSpace{"Local"};

    // 190-FISHEYE: dual-track circular fisheye (Osmo 360 VR180 / .osv)
    // 200-FISHEYE-TB: single-track top-bottom dual fisheye (QooCam 3 Ultra raw)
    // SBS-ERP-VR180: side-by-side equirectangular VR180 (MP4/JPEG W≈2H)
    // 2D: flat panel for other MP4/JPEG aspect ratios
    std::string VideoMode{"190-FISHEYE"};

    std::string VideoFileName;
    int VideoFd{-1};
    JavaVM* Vm{nullptr};
    jobject Activity{nullptr};

    struct {
        XrFormFactor FormFactor{XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY};

        XrViewConfigurationType ViewConfigType{XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};

        XrEnvironmentBlendMode EnvironmentBlendMode{XR_ENVIRONMENT_BLEND_MODE_OPAQUE};
    } Parsed;
};
