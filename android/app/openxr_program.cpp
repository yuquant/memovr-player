// Copyright (c) 2017-2022, The Khronos Group Inc.
//
// SPDX-License-Identifier: Apache-2.0

#include "pch.h"
#include "common.h"
#include "options.h"
#include "platformdata.h"
#include "platformplugin.h"
#include "graphicsplugin.h"
#include "openxr_program.h"
#include <common/xr_linear.h>
#include <array>
#include <algorithm>
#include <cmath>
#include "player.h"
#include "osv_stab.h"
#include <sys/time.h>

namespace {

#if !defined(XR_USE_PLATFORM_WIN32)
#define strcpy_s(dest, source) strncpy((dest), (source), sizeof(dest))
#endif

namespace Side {
const int LEFT = 0;
const int RIGHT = 1;
const int COUNT = 2;
}  // namespace Side

int mGsIndex = 0;
inline std::string GetXrVersionString(XrVersion ver) {
    return Fmt("%d.%d.%d", XR_VERSION_MAJOR(ver), XR_VERSION_MINOR(ver), XR_VERSION_PATCH(ver));
}

namespace Math {
namespace Pose {
XrPosef Identity() {
    XrPosef t{};
    t.orientation.w = 1;
    return t;
}

XrPosef Translation(const XrVector3f& translation) {
    XrPosef t = Identity();
    t.position = translation;
    return t;
}

XrPosef RotateCCWAboutYAxis(float radians, XrVector3f translation) {
    XrPosef t = Identity();
    t.orientation.x = 0.f;
    t.orientation.y = std::sin(radians * 0.5f);
    t.orientation.z = 0.f;
    t.orientation.w = std::cos(radians * 0.5f);
    t.position = translation;
    return t;
}
}  // namespace Pose
}  // namespace Math

inline XrReferenceSpaceCreateInfo GetXrReferenceSpaceCreateInfo(const std::string& referenceSpaceTypeStr) {
    XrReferenceSpaceCreateInfo referenceSpaceCreateInfo{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    referenceSpaceCreateInfo.poseInReferenceSpace = Math::Pose::Identity();
    if (EqualsIgnoreCase(referenceSpaceTypeStr, "View")) {
        referenceSpaceCreateInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    } else if (EqualsIgnoreCase(referenceSpaceTypeStr, "ViewFront")) {
        // Render head-locked 2m in front of device.
        referenceSpaceCreateInfo.poseInReferenceSpace = Math::Pose::Translation({0.f, 0.f, -2.f}),
        referenceSpaceCreateInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    } else if (EqualsIgnoreCase(referenceSpaceTypeStr, "Local")) {
        referenceSpaceCreateInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    } else if (EqualsIgnoreCase(referenceSpaceTypeStr, "Stage")) {
        referenceSpaceCreateInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
    } else if (EqualsIgnoreCase(referenceSpaceTypeStr, "StageLeft")) {
        referenceSpaceCreateInfo.poseInReferenceSpace = Math::Pose::RotateCCWAboutYAxis(0.f, {-2.f, 0.f, -2.f});
        referenceSpaceCreateInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
    } else if (EqualsIgnoreCase(referenceSpaceTypeStr, "StageRight")) {
        referenceSpaceCreateInfo.poseInReferenceSpace = Math::Pose::RotateCCWAboutYAxis(0.f, {2.f, 0.f, -2.f});
        referenceSpaceCreateInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
    } else if (EqualsIgnoreCase(referenceSpaceTypeStr, "StageLeftRotated")) {
        referenceSpaceCreateInfo.poseInReferenceSpace = Math::Pose::RotateCCWAboutYAxis(3.14f / 3.f, {-2.f, 0.5f, -2.f});
        referenceSpaceCreateInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
    } else if (EqualsIgnoreCase(referenceSpaceTypeStr, "StageRightRotated")) {
        referenceSpaceCreateInfo.poseInReferenceSpace = Math::Pose::RotateCCWAboutYAxis(-3.14f / 3.f, {2.f, 0.5f, -2.f});
        referenceSpaceCreateInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
    } else {
        throw std::invalid_argument(Fmt("Unknown reference space type '%s'", referenceSpaceTypeStr.c_str()));
    }
    return referenceSpaceCreateInfo;
}

struct OpenXrProgram : IOpenXrProgram {
    OpenXrProgram(const std::shared_ptr<Options>& options, const std::shared_ptr<IPlatformPlugin>& platformPlugin,
                  const std::shared_ptr<IGraphicsPlugin>& graphicsPlugin)
        : m_options(*options), m_platformPlugin(platformPlugin), m_graphicsPlugin(graphicsPlugin) {}

    ~OpenXrProgram() override {
        OsvStabStop();
        SavePlaybackPrefs();
        m_graphicsPlugin->EndVideoFrame();
        if (m_player) {
            m_player->stop();
            delete m_player;
            m_player = nullptr;
        }
        // Free large video layers before eye swapchains / session so Quest reclaims
        // GPU memory before the next VrActivity starts.
        DestroyVideoEquirectSwapchains();

        if (m_input.actionSet != XR_NULL_HANDLE) {
            for (auto hand : {Side::LEFT, Side::RIGHT}) {
                xrDestroySpace(m_input.handSpace[hand]);
            }
            xrDestroyActionSet(m_input.actionSet);
        }

        for (Swapchain swapchain : m_swapchains) {
            xrDestroySwapchain(swapchain.handle);
        }
        m_swapchains.clear();
        m_swapchainImages.clear();

        if (m_appSpace != XR_NULL_HANDLE) {
            xrDestroySpace(m_appSpace);
        }

        if (m_session != XR_NULL_HANDLE) {
            xrDestroySession(m_session);
            m_session = XR_NULL_HANDLE;
        }

        if (m_instance != XR_NULL_HANDLE) {
            xrDestroyInstance(m_instance);
            m_instance = XR_NULL_HANDLE;
        }
    }

    static void LogLayersAndExtensions() {
        // Write out extension properties for a given layer.
        const auto logExtensions = [](const char* layerName, int indent = 0) {
            uint32_t instanceExtensionCount;
            CHECK_XRCMD(xrEnumerateInstanceExtensionProperties(layerName, 0, &instanceExtensionCount, nullptr));
            std::vector<XrExtensionProperties> extensions(instanceExtensionCount);
            for (XrExtensionProperties& extension : extensions) {
                extension.type = XR_TYPE_EXTENSION_PROPERTIES;
            }
            CHECK_XRCMD(xrEnumerateInstanceExtensionProperties(layerName, (uint32_t)extensions.size(), &instanceExtensionCount, extensions.data()));

            const std::string indentStr(indent, ' ');
            Log::Write(Log::Level::Verbose, Fmt("%sAvailable Extensions: (%d)", indentStr.c_str(), instanceExtensionCount));
            for (const XrExtensionProperties& extension : extensions) {
                Log::Write(Log::Level::Verbose, Fmt("%sAvailable Extensions:  Name=%s", indentStr.c_str(), extension.extensionName, extension.extensionVersion));
            }
        };

        // Log non-layer extensions (layerName==nullptr).
        logExtensions(nullptr);

        // Log layers and any of their extensions.
        {
            uint32_t layerCount;
            CHECK_XRCMD(xrEnumerateApiLayerProperties(0, &layerCount, nullptr));
            std::vector<XrApiLayerProperties> layers(layerCount);
            for (XrApiLayerProperties& layer : layers) {
                layer.type = XR_TYPE_API_LAYER_PROPERTIES;
            }
            CHECK_XRCMD(xrEnumerateApiLayerProperties((uint32_t)layers.size(), &layerCount, layers.data()));

            Log::Write(Log::Level::Info, Fmt("Available Layers: (%d)", layerCount));
            for (const XrApiLayerProperties& layer : layers) {
                Log::Write(Log::Level::Verbose, Fmt("  Name=%s SpecVersion=%s LayerVersion=%d Description=%s", layer.layerName,
                               GetXrVersionString(layer.specVersion).c_str(), layer.layerVersion, layer.description));
                logExtensions(layer.layerName, 4);
            }
        }
    }

    void LogInstanceInfo() {
        CHECK(m_instance != XR_NULL_HANDLE);
        XrInstanceProperties instanceProperties{XR_TYPE_INSTANCE_PROPERTIES};
        CHECK_XRCMD(xrGetInstanceProperties(m_instance, &instanceProperties));
        Log::Write(Log::Level::Info, Fmt("Instance RuntimeName=%s RuntimeVersion=%s", instanceProperties.runtimeName,
                                         GetXrVersionString(instanceProperties.runtimeVersion).c_str()));
    }

    void CreateInstanceInternal() {
        CHECK(m_instance == XR_NULL_HANDLE);

        // Create union of extensions required by platform and graphics plugins.
        std::vector<const char*> extensions;

        // Transform platform and graphics extension std::strings to C strings.
        const std::vector<std::string> platformExtensions = m_platformPlugin->GetInstanceExtensions();
        std::transform(platformExtensions.begin(), platformExtensions.end(), std::back_inserter(extensions),
                       [](const std::string& ext) { return ext.c_str(); });
        const std::vector<std::string> graphicsExtensions = m_graphicsPlugin->GetInstanceExtensions();
        std::transform(graphicsExtensions.begin(), graphicsExtensions.end(), std::back_inserter(extensions),
                       [](const std::string& ext) { return ext.c_str(); });

        uint32_t extCount = 0;
        CHECK_XRCMD(xrEnumerateInstanceExtensionProperties(nullptr, 0, &extCount, nullptr));
        std::vector<XrExtensionProperties> extProps(extCount, {XR_TYPE_EXTENSION_PROPERTIES});
        CHECK_XRCMD(xrEnumerateInstanceExtensionProperties(nullptr, extCount, &extCount, extProps.data()));
        for (const XrExtensionProperties& ext : extProps) {
            if (strcmp(ext.extensionName, XR_FB_COLOR_SPACE_EXTENSION_NAME) == 0) {
                extensions.push_back(XR_FB_COLOR_SPACE_EXTENSION_NAME);
                m_hasColorSpaceExt = true;
            } else if (strcmp(ext.extensionName, XR_FB_COMPOSITION_LAYER_SETTINGS_EXTENSION_NAME) == 0) {
                extensions.push_back(XR_FB_COMPOSITION_LAYER_SETTINGS_EXTENSION_NAME);
                m_hasLayerSettingsExt = true;
            } else if (strcmp(ext.extensionName, XR_KHR_COMPOSITION_LAYER_EQUIRECT2_EXTENSION_NAME) == 0) {
                extensions.push_back(XR_KHR_COMPOSITION_LAYER_EQUIRECT2_EXTENSION_NAME);
                m_hasEquirect2Ext = true;
            }
        }

        Log::Write(Log::Level::Info,
                   Fmt("OpenXR extras: colorSpace=%d layerSettings=%d equirect2=%d", m_hasColorSpaceExt ? 1 : 0,
                       m_hasLayerSettingsExt ? 1 : 0, m_hasEquirect2Ext ? 1 : 0));

        XrInstanceCreateInfo createInfo{XR_TYPE_INSTANCE_CREATE_INFO};
        createInfo.next = m_platformPlugin->GetInstanceCreateExtension();
        createInfo.enabledExtensionCount = (uint32_t)extensions.size();
        createInfo.enabledExtensionNames = extensions.data();
        
        strcpy(createInfo.applicationInfo.applicationName, "HelloXR");
        createInfo.applicationInfo.apiVersion = XR_CURRENT_API_VERSION;

        CHECK_XRCMD(xrCreateInstance(&createInfo, &m_instance));
    }

    void CreateInstance() override {
        LogLayersAndExtensions();
        CreateInstanceInternal();
        LogInstanceInfo();
    }

    void LogViewConfigurations() {
        CHECK(m_instance != XR_NULL_HANDLE);
        CHECK(m_systemId != XR_NULL_SYSTEM_ID);

        uint32_t viewConfigTypeCount;
        CHECK_XRCMD(xrEnumerateViewConfigurations(m_instance, m_systemId, 0, &viewConfigTypeCount, nullptr));
        std::vector<XrViewConfigurationType> viewConfigTypes(viewConfigTypeCount);
        CHECK_XRCMD(xrEnumerateViewConfigurations(m_instance, m_systemId, viewConfigTypeCount, &viewConfigTypeCount, viewConfigTypes.data()));
        CHECK((uint32_t)viewConfigTypes.size() == viewConfigTypeCount);

        Log::Write(Log::Level::Info, Fmt("Available View Configuration Types: (%d)", viewConfigTypeCount));
        for (XrViewConfigurationType viewConfigType : viewConfigTypes) {
            Log::Write(Log::Level::Verbose, Fmt("  View Configuration Type: %s %s", to_string(viewConfigType),
                                                viewConfigType == m_options.Parsed.ViewConfigType ? "(Selected)" : ""));

            XrViewConfigurationProperties viewConfigProperties{XR_TYPE_VIEW_CONFIGURATION_PROPERTIES};
            CHECK_XRCMD(xrGetViewConfigurationProperties(m_instance, m_systemId, viewConfigType, &viewConfigProperties));

            Log::Write(Log::Level::Verbose, Fmt("  View configuration FovMutable=%s", viewConfigProperties.fovMutable == XR_TRUE ? "True" : "False"));

            uint32_t viewCount;
            CHECK_XRCMD(xrEnumerateViewConfigurationViews(m_instance, m_systemId, viewConfigType, 0, &viewCount, nullptr));
            if (viewCount > 0) {
                std::vector<XrViewConfigurationView> views(viewCount, {XR_TYPE_VIEW_CONFIGURATION_VIEW});
                CHECK_XRCMD(
                    xrEnumerateViewConfigurationViews(m_instance, m_systemId, viewConfigType, viewCount, &viewCount, views.data()));

                for (uint32_t i = 0; i < views.size(); i++) {
                    const XrViewConfigurationView& view = views[i];

                    Log::Write(Log::Level::Verbose, Fmt("    View [%d]: Recommended Width=%d Height=%d SampleCount=%d", i,
                                                        view.recommendedImageRectWidth, view.recommendedImageRectHeight,
                                                        view.recommendedSwapchainSampleCount));
                    Log::Write(Log::Level::Verbose,
                               Fmt("    View [%d]:     Maximum Width=%d Height=%d SampleCount=%d", i, view.maxImageRectWidth,
                                   view.maxImageRectHeight, view.maxSwapchainSampleCount));
                }
            } else {
                Log::Write(Log::Level::Error, Fmt("Empty view configuration type"));
            }

            LogEnvironmentBlendMode(viewConfigType);
        }
    }

    void LogEnvironmentBlendMode(XrViewConfigurationType type) {
        CHECK(m_instance != XR_NULL_HANDLE);
        CHECK(m_systemId != 0);

        uint32_t count;
        CHECK_XRCMD(xrEnumerateEnvironmentBlendModes(m_instance, m_systemId, type, 0, &count, nullptr));
        CHECK(count > 0);

        Log::Write(Log::Level::Info, Fmt("Available Environment Blend Mode count : (%d)", count));

        std::vector<XrEnvironmentBlendMode> blendModes(count);
        CHECK_XRCMD(xrEnumerateEnvironmentBlendModes(m_instance, m_systemId, type, count, &count, blendModes.data()));

        bool blendModeFound = false;
        for (XrEnvironmentBlendMode mode : blendModes) {
            const bool blendModeMatch = (mode == m_options.Parsed.EnvironmentBlendMode);
            Log::Write(Log::Level::Info, Fmt("Environment Blend Mode (%s) : %s", to_string(mode), blendModeMatch ? "(Selected)" : ""));
            blendModeFound |= blendModeMatch;
        }
        CHECK(blendModeFound);
    }

    void InitializeSystem() override {
        CHECK(m_instance != XR_NULL_HANDLE);
        CHECK(m_systemId == XR_NULL_SYSTEM_ID);

        XrSystemGetInfo systemInfo{XR_TYPE_SYSTEM_GET_INFO};
        systemInfo.formFactor = m_options.Parsed.FormFactor;
        CHECK_XRCMD(xrGetSystem(m_instance, &systemInfo, &m_systemId));

        Log::Write(Log::Level::Verbose, Fmt("Using system %d for form factor %s", m_systemId, to_string(m_options.Parsed.FormFactor)));
        CHECK(m_instance != XR_NULL_HANDLE);
        CHECK(m_systemId != XR_NULL_SYSTEM_ID);

        LogViewConfigurations();

        // The graphics API can initialize the graphics device now that the systemId and instance
        // handle are available.
        m_graphicsPlugin->SetVideoWidthHeight(m_videoWidth, m_videoHeight);
        m_graphicsPlugin->InitializeDevice(m_instance, m_systemId);
    }

    void LogReferenceSpaces() {
        CHECK(m_session != XR_NULL_HANDLE);

        uint32_t spaceCount;
        CHECK_XRCMD(xrEnumerateReferenceSpaces(m_session, 0, &spaceCount, nullptr));
        std::vector<XrReferenceSpaceType> spaces(spaceCount);
        CHECK_XRCMD(xrEnumerateReferenceSpaces(m_session, spaceCount, &spaceCount, spaces.data()));

        Log::Write(Log::Level::Info, Fmt("Available reference spaces: %d", spaceCount));
        for (XrReferenceSpaceType space : spaces) {
            Log::Write(Log::Level::Verbose, Fmt("  Name: %s", to_string(space)));
        }
    }

    struct InputState {
        XrActionSet actionSet{XR_NULL_HANDLE};
        XrAction poseAction{XR_NULL_HANDLE};
        XrAction aimAction{XR_NULL_HANDLE};
        XrAction vibrateAction{XR_NULL_HANDLE};
        std::array<XrPath, Side::COUNT> handSubactionPath;
        std::array<XrSpace, Side::COUNT> handSpace;
        std::array<XrSpace, Side::COUNT> aimSpace;

        XrAction joystickClickAction{XR_NULL_HANDLE};
        XrAction joystickTouchAction{XR_NULL_HANDLE};
        XrAction joystickAction{XR_NULL_HANDLE};
        XrAction triggerAction{XR_NULL_HANDLE};
        XrAction triggerTouchAction{XR_NULL_HANDLE};
        XrAction triggerValueAction{XR_NULL_HANDLE};
        XrAction gripClickAction{XR_NULL_HANDLE};
        XrAction gripValueAction{XR_NULL_HANDLE};
        XrAction AAction{XR_NULL_HANDLE};
        XrAction BAction{XR_NULL_HANDLE};
        XrAction XAction{XR_NULL_HANDLE};
        XrAction YAction{XR_NULL_HANDLE};
        XrAction menuAction{XR_NULL_HANDLE};
    };

    bool m_triggerWasDown[Side::COUNT]{};

    void InitializeActions() {
        // Create an action set.
        {
            XrActionSetCreateInfo actionSetInfo{XR_TYPE_ACTION_SET_CREATE_INFO};
            strcpy_s(actionSetInfo.actionSetName, "gameplay");
            strcpy_s(actionSetInfo.localizedActionSetName, "Gameplay");
            actionSetInfo.priority = 0;
            CHECK_XRCMD(xrCreateActionSet(m_instance, &actionSetInfo, &m_input.actionSet));
        }

        // Get the XrPath for the left and right hands - we will use them as subaction paths.
        CHECK_XRCMD(xrStringToPath(m_instance, "/user/hand/left", &m_input.handSubactionPath[Side::LEFT]));
        CHECK_XRCMD(xrStringToPath(m_instance, "/user/hand/right", &m_input.handSubactionPath[Side::RIGHT]));

        // Create actions.
        {
            // Create an input action getting the left and right hand poses.
            XrActionCreateInfo actionInfo{XR_TYPE_ACTION_CREATE_INFO};
            actionInfo.actionType = XR_ACTION_TYPE_POSE_INPUT;
            strcpy_s(actionInfo.actionName, "hand_pose");
            strcpy_s(actionInfo.localizedActionName, "Hand Pose");
            actionInfo.countSubactionPaths = uint32_t(m_input.handSubactionPath.size());
            actionInfo.subactionPaths = m_input.handSubactionPath.data();
            CHECK_XRCMD(xrCreateAction(m_input.actionSet, &actionInfo, &m_input.poseAction));

            actionInfo.actionType = XR_ACTION_TYPE_POSE_INPUT;
            strcpy_s(actionInfo.actionName, "aim_pose");
            strcpy_s(actionInfo.localizedActionName, "Aim Pose");
            actionInfo.countSubactionPaths = uint32_t(m_input.handSubactionPath.size());
            actionInfo.subactionPaths = m_input.handSubactionPath.data();
            CHECK_XRCMD(xrCreateAction(m_input.actionSet, &actionInfo, &m_input.aimAction));

            // Create output actions for vibrating the left and right controller.
            actionInfo.actionType = XR_ACTION_TYPE_VIBRATION_OUTPUT;
            strcpy_s(actionInfo.actionName, "vibrate_hand");
            strcpy_s(actionInfo.localizedActionName, "Vibrate Hand");
            actionInfo.countSubactionPaths = uint32_t(m_input.handSubactionPath.size());
            actionInfo.subactionPaths = m_input.handSubactionPath.data();
            CHECK_XRCMD(xrCreateAction(m_input.actionSet, &actionInfo, &m_input.vibrateAction));

            actionInfo.actionType = XR_ACTION_TYPE_FLOAT_INPUT;
            strcpy_s(actionInfo.actionName, "trigger_value");
            strcpy_s(actionInfo.localizedActionName, "Trigger Value");
            actionInfo.countSubactionPaths = uint32_t(m_input.handSubactionPath.size());
            actionInfo.subactionPaths = m_input.handSubactionPath.data();
            CHECK_XRCMD(xrCreateAction(m_input.actionSet, &actionInfo, &m_input.triggerAction));

            actionInfo.actionType = XR_ACTION_TYPE_BOOLEAN_INPUT;
            strcpy_s(actionInfo.actionName, "joystickclick");
            strcpy_s(actionInfo.localizedActionName, "Joystickclick");
            actionInfo.countSubactionPaths = uint32_t(m_input.handSubactionPath.size());
            actionInfo.subactionPaths = m_input.handSubactionPath.data();
            CHECK_XRCMD(xrCreateAction(m_input.actionSet, &actionInfo, &m_input.joystickClickAction));

            actionInfo.actionType = XR_ACTION_TYPE_BOOLEAN_INPUT;
            strcpy_s(actionInfo.actionName, "joysticktouch");
            strcpy_s(actionInfo.localizedActionName, "Joysticktouch");
            actionInfo.countSubactionPaths = uint32_t(m_input.handSubactionPath.size());
            actionInfo.subactionPaths = m_input.handSubactionPath.data();
            CHECK_XRCMD(xrCreateAction(m_input.actionSet, &actionInfo, &m_input.joystickTouchAction));

            actionInfo.actionType = XR_ACTION_TYPE_VECTOR2F_INPUT;
            strcpy_s(actionInfo.actionName, "joystick");
            strcpy_s(actionInfo.localizedActionName, "Joystick");
            actionInfo.countSubactionPaths = uint32_t(m_input.handSubactionPath.size());
            actionInfo.subactionPaths = m_input.handSubactionPath.data();
            CHECK_XRCMD(xrCreateAction(m_input.actionSet, &actionInfo, &m_input.joystickAction));

            actionInfo.actionType = XR_ACTION_TYPE_FLOAT_INPUT;
            strcpy_s(actionInfo.actionName, "trigger");
            strcpy_s(actionInfo.localizedActionName, "Trigger");
            actionInfo.countSubactionPaths = uint32_t(m_input.handSubactionPath.size());
            actionInfo.subactionPaths = m_input.handSubactionPath.data();
            CHECK_XRCMD(xrCreateAction(m_input.actionSet, &actionInfo, &m_input.triggerAction));

            actionInfo.actionType = XR_ACTION_TYPE_BOOLEAN_INPUT;
            strcpy_s(actionInfo.actionName, "triggertouch");
            strcpy_s(actionInfo.localizedActionName, "Triggertouch");
            actionInfo.countSubactionPaths = uint32_t(m_input.handSubactionPath.size());
            actionInfo.subactionPaths = m_input.handSubactionPath.data();
            CHECK_XRCMD(xrCreateAction(m_input.actionSet, &actionInfo, &m_input.triggerTouchAction));

            actionInfo.actionType = XR_ACTION_TYPE_BOOLEAN_INPUT;
            strcpy_s(actionInfo.actionName, "gripclick");
            strcpy_s(actionInfo.localizedActionName, "Gripclick");
            actionInfo.countSubactionPaths = uint32_t(m_input.handSubactionPath.size());
            actionInfo.subactionPaths = m_input.handSubactionPath.data();
            CHECK_XRCMD(xrCreateAction(m_input.actionSet, &actionInfo, &m_input.gripClickAction));

            actionInfo.actionType = XR_ACTION_TYPE_FLOAT_INPUT;
            strcpy_s(actionInfo.actionName, "gripvalue");
            strcpy_s(actionInfo.localizedActionName, "Gripvalue");
            actionInfo.countSubactionPaths = uint32_t(m_input.handSubactionPath.size());
            actionInfo.subactionPaths = m_input.handSubactionPath.data();
            CHECK_XRCMD(xrCreateAction(m_input.actionSet, &actionInfo, &m_input.gripValueAction));

            actionInfo.actionType = XR_ACTION_TYPE_BOOLEAN_INPUT;
            strcpy_s(actionInfo.actionName, "akey");
            strcpy_s(actionInfo.localizedActionName, "Akey");
            actionInfo.countSubactionPaths = uint32_t(m_input.handSubactionPath.size());
            actionInfo.subactionPaths = m_input.handSubactionPath.data();
            CHECK_XRCMD(xrCreateAction(m_input.actionSet, &actionInfo, &m_input.AAction));

            actionInfo.actionType = XR_ACTION_TYPE_BOOLEAN_INPUT;
            strcpy_s(actionInfo.actionName, "bkey");
            strcpy_s(actionInfo.localizedActionName, "Bkey");
            actionInfo.countSubactionPaths = uint32_t(m_input.handSubactionPath.size());
            actionInfo.subactionPaths = m_input.handSubactionPath.data();
            CHECK_XRCMD(xrCreateAction(m_input.actionSet, &actionInfo, &m_input.BAction));

            actionInfo.actionType = XR_ACTION_TYPE_BOOLEAN_INPUT;
            strcpy_s(actionInfo.actionName, "xkey");
            strcpy_s(actionInfo.localizedActionName, "Xkey");
            actionInfo.countSubactionPaths = uint32_t(m_input.handSubactionPath.size());
            actionInfo.subactionPaths = m_input.handSubactionPath.data();
            CHECK_XRCMD(xrCreateAction(m_input.actionSet, &actionInfo, &m_input.XAction));

            actionInfo.actionType = XR_ACTION_TYPE_BOOLEAN_INPUT;
            strcpy_s(actionInfo.actionName, "ykey");
            strcpy_s(actionInfo.localizedActionName, "Ykey");
            actionInfo.countSubactionPaths = uint32_t(m_input.handSubactionPath.size());
            actionInfo.subactionPaths = m_input.handSubactionPath.data();
            CHECK_XRCMD(xrCreateAction(m_input.actionSet, &actionInfo, &m_input.YAction));

            actionInfo.actionType = XR_ACTION_TYPE_BOOLEAN_INPUT;
            strcpy_s(actionInfo.actionName, "menukey");
            strcpy_s(actionInfo.localizedActionName, "Menukey");
            actionInfo.countSubactionPaths = uint32_t(m_input.handSubactionPath.size());
            actionInfo.subactionPaths = m_input.handSubactionPath.data();
            CHECK_XRCMD(xrCreateAction(m_input.actionSet, &actionInfo, &m_input.menuAction));       
        }

        std::array<XrPath, Side::COUNT> squeezeValuePath;
        std::array<XrPath, Side::COUNT> squeezeClickPath;
        std::array<XrPath, Side::COUNT> posePath;
        std::array<XrPath, Side::COUNT> aimPath;
        std::array<XrPath, Side::COUNT> hapticPath;
        std::array<XrPath, Side::COUNT> triggerValuePath;
        std::array<XrPath, Side::COUNT> thumbstickClickPath;
        std::array<XrPath, Side::COUNT> thumbstickTouchPath;
        std::array<XrPath, Side::COUNT> thumbstickPosPath;
        std::array<XrPath, Side::COUNT> triggerTouchPath;
        std::array<XrPath, Side::COUNT> AClickPath;
        std::array<XrPath, Side::COUNT> BClickPath;
        std::array<XrPath, Side::COUNT> XClickPath;
        std::array<XrPath, Side::COUNT> YClickPath;
        std::array<XrPath, Side::COUNT> menuPath;

        CHECK_XRCMD(xrStringToPath(m_instance, "/user/hand/left/input/thumbstick/click", &thumbstickClickPath[Side::LEFT]));
        CHECK_XRCMD(xrStringToPath(m_instance, "/user/hand/right/input/thumbstick/click", &thumbstickClickPath[Side::RIGHT]));
        CHECK_XRCMD(xrStringToPath(m_instance, "/user/hand/left/input/thumbstick/touch", &thumbstickTouchPath[Side::LEFT]));
        CHECK_XRCMD(xrStringToPath(m_instance, "/user/hand/right/input/thumbstick/touch", &thumbstickTouchPath[Side::RIGHT]));
        CHECK_XRCMD(xrStringToPath(m_instance, "/user/hand/left/input/thumbstick", &thumbstickPosPath[Side::LEFT]));
        CHECK_XRCMD(xrStringToPath(m_instance, "/user/hand/right/input/thumbstick", &thumbstickPosPath[Side::RIGHT]));

        CHECK_XRCMD(xrStringToPath(m_instance, "/user/hand/left/input/trigger/value", &triggerValuePath[Side::LEFT]));
        CHECK_XRCMD(xrStringToPath(m_instance, "/user/hand/right/input/trigger/value", &triggerValuePath[Side::RIGHT]));
        CHECK_XRCMD(xrStringToPath(m_instance, "/user/hand/left/input/trigger/touch", &triggerTouchPath[Side::LEFT]));
        CHECK_XRCMD(xrStringToPath(m_instance, "/user/hand/right/input/trigger/touch", &triggerTouchPath[Side::RIGHT]));

        CHECK_XRCMD(xrStringToPath(m_instance, "/user/hand/left/input/squeeze/value", &squeezeValuePath[Side::LEFT]));
        CHECK_XRCMD(xrStringToPath(m_instance, "/user/hand/right/input/squeeze/value", &squeezeValuePath[Side::RIGHT]));
        CHECK_XRCMD(xrStringToPath(m_instance, "/user/hand/left/input/squeeze/click", &squeezeClickPath[Side::LEFT]));
        CHECK_XRCMD(xrStringToPath(m_instance, "/user/hand/right/input/squeeze/click", &squeezeClickPath[Side::RIGHT]));

        CHECK_XRCMD(xrStringToPath(m_instance, "/user/hand/left/input/grip/pose", &posePath[Side::LEFT]));
        CHECK_XRCMD(xrStringToPath(m_instance, "/user/hand/right/input/grip/pose", &posePath[Side::RIGHT]));
        CHECK_XRCMD(xrStringToPath(m_instance, "/user/hand/left/input/aim/pose", &aimPath[Side::LEFT]));
        CHECK_XRCMD(xrStringToPath(m_instance, "/user/hand/right/input/aim/pose", &aimPath[Side::RIGHT]));

        CHECK_XRCMD(xrStringToPath(m_instance, "/user/hand/right/input/a/click", &AClickPath[Side::RIGHT]));
        CHECK_XRCMD(xrStringToPath(m_instance, "/user/hand/right/input/b/click", &BClickPath[Side::RIGHT]));
        CHECK_XRCMD(xrStringToPath(m_instance, "/user/hand/left/input/x/click", &XClickPath[Side::LEFT]));
        CHECK_XRCMD(xrStringToPath(m_instance, "/user/hand/left/input/y/click", &YClickPath[Side::LEFT]));

        // Pico: back/click; Quest Touch: menu/click (left only).
        XrPath picoMenuPath[Side::COUNT];
        XrPath oculusMenuPath;
        CHECK_XRCMD(xrStringToPath(m_instance, "/user/hand/left/input/back/click", &picoMenuPath[Side::LEFT]));
        CHECK_XRCMD(xrStringToPath(m_instance, "/user/hand/right/input/back/click", &picoMenuPath[Side::RIGHT]));
        CHECK_XRCMD(xrStringToPath(m_instance, "/user/hand/left/input/menu/click", &oculusMenuPath));
        menuPath[Side::LEFT] = picoMenuPath[Side::LEFT];
        menuPath[Side::RIGHT] = picoMenuPath[Side::RIGHT];

        CHECK_XRCMD(xrStringToPath(m_instance, "/user/hand/left/output/haptic", &hapticPath[Side::LEFT]));
        CHECK_XRCMD(xrStringToPath(m_instance, "/user/hand/right/output/haptic", &hapticPath[Side::RIGHT]));

        // Unsupported profiles return XR_ERROR_PATH_UNSUPPORTED (e.g. Pico profile on Quest).
        auto suggestBindings = [&](const char* profilePath, const std::vector<XrActionSuggestedBinding>& bindings) -> bool {
            XrPath profile;
            CHECK_XRCMD(xrStringToPath(m_instance, profilePath, &profile));
            XrInteractionProfileSuggestedBinding suggestedBindings{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
            suggestedBindings.interactionProfile = profile;
            suggestedBindings.suggestedBindings = bindings.data();
            suggestedBindings.countSuggestedBindings = (uint32_t)bindings.size();
            const XrResult res = xrSuggestInteractionProfileBindings(m_instance, &suggestedBindings);
            if (XR_FAILED(res)) {
                Log::Write(Log::Level::Warning,
                           Fmt("Skip interaction profile %s: %s", profilePath, to_string(res)));
                return false;
            }
            Log::Write(Log::Level::Info, Fmt("Suggested interaction profile %s", profilePath));
            return true;
        };

        // Shared core bindings (valid on both Pico neo3 and Oculus Touch).
        const std::vector<XrActionSuggestedBinding> sharedCore = {
            {m_input.joystickClickAction, thumbstickClickPath[Side::LEFT]},
            {m_input.joystickClickAction, thumbstickClickPath[Side::RIGHT]},
            {m_input.joystickTouchAction, thumbstickTouchPath[Side::LEFT]},
            {m_input.joystickTouchAction, thumbstickTouchPath[Side::RIGHT]},
            {m_input.joystickAction, thumbstickPosPath[Side::LEFT]},
            {m_input.joystickAction, thumbstickPosPath[Side::RIGHT]},
            {m_input.triggerAction, triggerValuePath[Side::LEFT]},
            {m_input.triggerAction, triggerValuePath[Side::RIGHT]},
            {m_input.triggerTouchAction, triggerTouchPath[Side::LEFT]},
            {m_input.triggerTouchAction, triggerTouchPath[Side::RIGHT]},
            {m_input.gripValueAction, squeezeValuePath[Side::LEFT]},
            {m_input.gripValueAction, squeezeValuePath[Side::RIGHT]},
            {m_input.poseAction, posePath[Side::LEFT]},
            {m_input.poseAction, posePath[Side::RIGHT]},
            {m_input.aimAction, aimPath[Side::LEFT]},
            {m_input.aimAction, aimPath[Side::RIGHT]},
            {m_input.AAction, AClickPath[Side::RIGHT]},
            {m_input.BAction, BClickPath[Side::RIGHT]},
            {m_input.XAction, XClickPath[Side::LEFT]},
            {m_input.YAction, YClickPath[Side::LEFT]},
            {m_input.vibrateAction, hapticPath[Side::LEFT]},
            {m_input.vibrateAction, hapticPath[Side::RIGHT]},
        };

        bool anyProfile = false;

        // Pico neo3: squeeze/click + back/click on both hands.
        {
            std::vector<XrActionSuggestedBinding> bindings = sharedCore;
            bindings.push_back({m_input.gripClickAction, squeezeClickPath[Side::LEFT]});
            bindings.push_back({m_input.gripClickAction, squeezeClickPath[Side::RIGHT]});
            bindings.push_back({m_input.menuAction, picoMenuPath[Side::LEFT]});
            bindings.push_back({m_input.menuAction, picoMenuPath[Side::RIGHT]});
            anyProfile |= suggestBindings("/interaction_profiles/pico/neo3_controller", bindings);
        }

        // Oculus / Meta Touch (Quest 2/3): no squeeze/click; menu on left only.
        {
            std::vector<XrActionSuggestedBinding> bindings = sharedCore;
            bindings.push_back({m_input.menuAction, oculusMenuPath});
            anyProfile |= suggestBindings("/interaction_profiles/oculus/touch_controller", bindings);
        }
        CHECK_MSG(anyProfile, "No controller interaction profile accepted by runtime");

        XrActionSpaceCreateInfo actionSpaceInfo{XR_TYPE_ACTION_SPACE_CREATE_INFO};
        actionSpaceInfo.action = m_input.poseAction;
        actionSpaceInfo.poseInActionSpace.orientation.w = 1.f;
        actionSpaceInfo.subactionPath = m_input.handSubactionPath[Side::LEFT];
        CHECK_XRCMD(xrCreateActionSpace(m_session, &actionSpaceInfo, &m_input.handSpace[Side::LEFT]));
        actionSpaceInfo.subactionPath = m_input.handSubactionPath[Side::RIGHT];
        CHECK_XRCMD(xrCreateActionSpace(m_session, &actionSpaceInfo, &m_input.handSpace[Side::RIGHT]));

        actionSpaceInfo.action = m_input.aimAction;
        actionSpaceInfo.poseInActionSpace.orientation.w = 1.0f;
        actionSpaceInfo.subactionPath = m_input.handSubactionPath[Side::LEFT];
        CHECK_XRCMD(xrCreateActionSpace(m_session, &actionSpaceInfo, &m_input.aimSpace[Side::LEFT]));
        actionSpaceInfo.subactionPath = m_input.handSubactionPath[Side::RIGHT];
        CHECK_XRCMD(xrCreateActionSpace(m_session, &actionSpaceInfo, &m_input.aimSpace[Side::RIGHT]));

        XrSessionActionSetsAttachInfo attachInfo{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
        attachInfo.countActionSets = 1;
        attachInfo.actionSets = &m_input.actionSet;
        CHECK_XRCMD(xrAttachSessionActionSets(m_session, &attachInfo));
    }

    void InitializeSession() override {
        CHECK(m_instance != XR_NULL_HANDLE);
        CHECK(m_session == XR_NULL_HANDLE);

        Log::Write(Log::Level::Verbose, Fmt("Creating session..."));
        XrSessionCreateInfo createInfo{XR_TYPE_SESSION_CREATE_INFO};
        createInfo.next = m_graphicsPlugin->GetGraphicsBinding();
        createInfo.systemId = m_systemId;
        CHECK_XRCMD(xrCreateSession(m_instance, &createInfo, &m_session));

        if (m_hasColorSpaceExt) {
            PFN_xrSetColorSpaceFB setColorSpace = nullptr;
            xrGetInstanceProcAddr(m_instance, "xrSetColorSpaceFB", reinterpret_cast<PFN_xrVoidFunction*>(&setColorSpace));
            if (setColorSpace) {
                XrResult cs = setColorSpace(m_session, XR_COLOR_SPACE_REC709_FB);
                Log::Write(Log::Level::Info, Fmt("xrSetColorSpaceFB Rec709 result=%d", cs));
            }
        }

        LogReferenceSpaces();
        InitializeActions();

        XrReferenceSpaceCreateInfo referenceSpaceCreateInfo = GetXrReferenceSpaceCreateInfo(m_options.AppSpace);
        CHECK_XRCMD(xrCreateReferenceSpace(m_session, &referenceSpaceCreateInfo, &m_appSpace));
    }

    void CreateSwapchains() override {
        CHECK(m_session != XR_NULL_HANDLE);
        CHECK(m_swapchains.empty());
        CHECK(m_configViews.empty());

        // Read graphics properties for preferred swapchain length and logging.
        XrSystemProperties systemProperties{XR_TYPE_SYSTEM_PROPERTIES};
        CHECK_XRCMD(xrGetSystemProperties(m_instance, m_systemId, &systemProperties));

        // Log system properties.
        m_maxSwapchainWidth = systemProperties.graphicsProperties.maxSwapchainImageWidth;
        m_maxSwapchainHeight = systemProperties.graphicsProperties.maxSwapchainImageHeight;
        Log::Write(Log::Level::Info, Fmt("System Properties: Name=%s VendorId=%d", systemProperties.systemName, systemProperties.vendorId));
        Log::Write(Log::Level::Info, Fmt("System Graphics Properties: MaxWidth=%d MaxHeight=%d MaxLayers=%d",
                                         m_maxSwapchainWidth, m_maxSwapchainHeight,
                                         systemProperties.graphicsProperties.maxLayerCount));
        Log::Write(Log::Level::Info, Fmt("System Tracking Properties: OrientationTracking=%s PositionTracking=%s",
                                         systemProperties.trackingProperties.orientationTracking == XR_TRUE ? "True" : "False",
                                         systemProperties.trackingProperties.positionTracking == XR_TRUE ? "True" : "False"));

        // Note: No other view configurations exist at the time this code was written. If this
        // condition is not met, the project will need to be audited to see how support should be
        // added.
        CHECK_MSG(m_options.Parsed.ViewConfigType == XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, "Unsupported view configuration type");

        // Query and cache view configuration views.
        uint32_t viewCount;
        CHECK_XRCMD(xrEnumerateViewConfigurationViews(m_instance, m_systemId, m_options.Parsed.ViewConfigType, 0, &viewCount, nullptr));
        m_configViews.resize(viewCount, {XR_TYPE_VIEW_CONFIGURATION_VIEW});
        CHECK_XRCMD(xrEnumerateViewConfigurationViews(m_instance, m_systemId, m_options.Parsed.ViewConfigType, viewCount, &viewCount, m_configViews.data()));

        // Create and cache view buffer for xrLocateViews later.
        m_views.resize(viewCount, {XR_TYPE_VIEW});

        // Create the swapchain and get the images.
        if (viewCount > 0) {
            // Select a swapchain format.
            uint32_t swapchainFormatCount;
            CHECK_XRCMD(xrEnumerateSwapchainFormats(m_session, 0, &swapchainFormatCount, nullptr));
            std::vector<int64_t> swapchainFormats(swapchainFormatCount);
            CHECK_XRCMD(xrEnumerateSwapchainFormats(m_session, (uint32_t)swapchainFormats.size(), &swapchainFormatCount, swapchainFormats.data()));
            CHECK(swapchainFormatCount == swapchainFormats.size());
            m_colorSwapchainFormat = m_graphicsPlugin->SelectColorSwapchainFormat(swapchainFormats);

            // Print swapchain formats and the selected one.
            {
                std::string swapchainFormatsString;
                for (int64_t format : swapchainFormats) {
                    const bool selected = format == m_colorSwapchainFormat;
                    swapchainFormatsString += " ";
                    if (selected) {
                        swapchainFormatsString += "[";
                    }
                    swapchainFormatsString += std::to_string(format);
                    if (selected) {
                        swapchainFormatsString += "]";
                    }
                }
                Log::Write(Log::Level::Verbose, Fmt("Swapchain Formats: %s", swapchainFormatsString.c_str()));
            }

            // Create a swapchain for each view.
            for (uint32_t i = 0; i < viewCount; i++) {
                const XrViewConfigurationView& vp = m_configViews[i];
                // Aim near panel native res: Pico 4 ~2160, Quest 3 ~2064x2208. Cap by maxImageRect*.
                uint32_t width = vp.recommendedImageRectWidth;
                uint32_t height = vp.recommendedImageRectHeight;
                if (vp.maxImageRectWidth > 0) {
#if defined(VR_PLATFORM_QUEST)
                    // Projection path carries the video again — aim near panel native.
                    uint32_t target = std::max(width * 7u / 4u, 2208u);
#else
                    uint32_t target = std::max(width * 3u / 2u, 2160u);
#endif
                    width = std::min(vp.maxImageRectWidth, target);
                }
                if (vp.maxImageRectHeight > 0) {
#if defined(VR_PLATFORM_QUEST)
                    uint32_t target = std::max(height * 7u / 4u, 2208u);
#else
                    uint32_t target = std::max(height * 3u / 2u, 2160u);
#endif
                    height = std::min(vp.maxImageRectHeight, target);
                }
                Log::Write(Log::Level::Info,
                           Fmt("Creating swapchain for view %d with dimensions Width=%d Height=%d SampleCount=%d", i,
                               width, height, vp.recommendedSwapchainSampleCount));

                // Create the swapchain.
                XrSwapchainCreateInfo swapchainCreateInfo{XR_TYPE_SWAPCHAIN_CREATE_INFO};
                swapchainCreateInfo.arraySize = 1;
                swapchainCreateInfo.format = m_colorSwapchainFormat;
                swapchainCreateInfo.width = width;
                swapchainCreateInfo.height = height;
                swapchainCreateInfo.mipCount = 1;
                swapchainCreateInfo.faceCount = 1;
                swapchainCreateInfo.sampleCount = m_graphicsPlugin->GetSupportedSwapchainSampleCount(vp);
                swapchainCreateInfo.usageFlags = XR_SWAPCHAIN_USAGE_SAMPLED_BIT | XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
                Swapchain swapchain;
                swapchain.width = swapchainCreateInfo.width;
                swapchain.height = swapchainCreateInfo.height;
                CHECK_XRCMD(xrCreateSwapchain(m_session, &swapchainCreateInfo, &swapchain.handle));

                m_swapchains.push_back(swapchain);

                uint32_t imageCount;
                CHECK_XRCMD(xrEnumerateSwapchainImages(swapchain.handle, 0, &imageCount, nullptr));
                // XXX This should really just return XrSwapchainImageBaseHeader*
                std::vector<XrSwapchainImageBaseHeader*> swapchainImages =
                    m_graphicsPlugin->AllocateSwapchainImageStructs(imageCount, swapchainCreateInfo);
                CHECK_XRCMD(xrEnumerateSwapchainImages(swapchain.handle, imageCount, &imageCount, swapchainImages[0]));

                m_swapchainImages.insert(std::make_pair(swapchain.handle, std::move(swapchainImages)));
            }
        }
    }

    // Return event if one is available, otherwise return null.
    const XrEventDataBaseHeader* TryReadNextEvent() {
        // It is sufficient to clear the just the XrEventDataBuffer header to
        // XR_TYPE_EVENT_DATA_BUFFER
        XrEventDataBaseHeader* baseHeader = reinterpret_cast<XrEventDataBaseHeader*>(&m_eventDataBuffer);
        *baseHeader = {XR_TYPE_EVENT_DATA_BUFFER};
        const XrResult xr = xrPollEvent(m_instance, &m_eventDataBuffer);
        if (xr == XR_SUCCESS) {
            if (baseHeader->type == XR_TYPE_EVENT_DATA_EVENTS_LOST) {
                const XrEventDataEventsLost* const eventsLost = reinterpret_cast<const XrEventDataEventsLost*>(baseHeader);
                Log::Write(Log::Level::Warning, Fmt("%d events lost", eventsLost));
            }
            return baseHeader;
        }
        if (xr == XR_EVENT_UNAVAILABLE) {
            return nullptr;
        }
        THROW_XR(xr, "xrPollEvent");
    }

    void PollEvents(bool* exitRenderLoop, bool* requestRestart) override {
        *exitRenderLoop = *requestRestart = false;

        // Process all pending messages.
        while (const XrEventDataBaseHeader* event = TryReadNextEvent()) {
            switch (event->type) {
                case XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING: {
                    const auto& instanceLossPending = *reinterpret_cast<const XrEventDataInstanceLossPending*>(event);
                    Log::Write(Log::Level::Warning, Fmt("XrEventDataInstanceLossPending by %lld", instanceLossPending.lossTime));
                    *exitRenderLoop = true;
                    *requestRestart = true;
                    return;
                }
                case XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED: {
                    auto sessionStateChangedEvent = *reinterpret_cast<const XrEventDataSessionStateChanged*>(event);
                    HandleSessionStateChangedEvent(sessionStateChangedEvent, exitRenderLoop, requestRestart);
                    break;
                }
                case XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED:
                    LogActionSourceName(m_input.poseAction, "Pose");
                    LogActionSourceName(m_input.vibrateAction, "Vibrate");
                    break;
                case XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING:
                default: {
                    Log::Write(Log::Level::Verbose, Fmt("Ignoring event type %d", event->type));
                    break;
                }
            }
        }

        if (m_requestExit) {
            *exitRenderLoop = true;
            *requestRestart = false;
        }
    }

    void HandleSessionStateChangedEvent(const XrEventDataSessionStateChanged& stateChangedEvent, bool* exitRenderLoop,
                                        bool* requestRestart) {
        const XrSessionState oldState = m_sessionState;
        m_sessionState = stateChangedEvent.state;

        Log::Write(Log::Level::Info, Fmt("XrEventDataSessionStateChanged: state %s->%s session=%lld time=%lld", to_string(oldState),
                                         to_string(m_sessionState), stateChangedEvent.session, stateChangedEvent.time));

        if ((stateChangedEvent.session != XR_NULL_HANDLE) && (stateChangedEvent.session != m_session)) {
            Log::Write(Log::Level::Error, "XrEventDataSessionStateChanged for unknown session");
            return;
        }

        switch (m_sessionState) {
            case XR_SESSION_STATE_READY: {
                CHECK(m_session != XR_NULL_HANDLE);
                XrSessionBeginInfo sessionBeginInfo{XR_TYPE_SESSION_BEGIN_INFO};
                sessionBeginInfo.primaryViewConfigurationType = m_options.Parsed.ViewConfigType;
                CHECK_XRCMD(xrBeginSession(m_session, &sessionBeginInfo));
                m_sessionRunning = true;
                break;
            }
            case XR_SESSION_STATE_STOPPING: {
                CHECK(m_session != XR_NULL_HANDLE);
                m_sessionRunning = false;
                CHECK_XRCMD(xrEndSession(m_session))
                break;
            }
            case XR_SESSION_STATE_FOCUSED: {
                m_hadFocusedSession = true;
                break;
            }
            case XR_SESSION_STATE_EXITING: {
                // Quest may emit EXITING during 2D→immersive handoff before we
                // ever gain focus. Ignoring that avoids an instant flash-exit.
                if (m_hadFocusedSession || m_requestExit) {
                    *exitRenderLoop = true;
                    *requestRestart = false;
                } else {
                    Log::Write(Log::Level::Warning, "Ignoring XR_SESSION_STATE_EXITING before focus");
                }
                break;
            }
            case XR_SESSION_STATE_LOSS_PENDING: {
                *exitRenderLoop = true;
                *requestRestart = true;
                break;
            }
            default:
                break;
        }
    }

    void LogActionSourceName(XrAction action, const std::string& actionName) const {
        XrBoundSourcesForActionEnumerateInfo getInfo = {XR_TYPE_BOUND_SOURCES_FOR_ACTION_ENUMERATE_INFO};
        getInfo.action = action;
        uint32_t pathCount = 0;
        CHECK_XRCMD(xrEnumerateBoundSourcesForAction(m_session, &getInfo, 0, &pathCount, nullptr));
        std::vector<XrPath> paths(pathCount);
        CHECK_XRCMD(xrEnumerateBoundSourcesForAction(m_session, &getInfo, uint32_t(paths.size()), &pathCount, paths.data()));

        std::string sourceName;
        for (uint32_t i = 0; i < pathCount; ++i) {
            constexpr XrInputSourceLocalizedNameFlags all = XR_INPUT_SOURCE_LOCALIZED_NAME_USER_PATH_BIT |
                                                            XR_INPUT_SOURCE_LOCALIZED_NAME_INTERACTION_PROFILE_BIT |
                                                            XR_INPUT_SOURCE_LOCALIZED_NAME_COMPONENT_BIT;

            XrInputSourceLocalizedNameGetInfo nameInfo = {XR_TYPE_INPUT_SOURCE_LOCALIZED_NAME_GET_INFO};
            nameInfo.sourcePath = paths[i];
            nameInfo.whichComponents = all;

            uint32_t size = 0;
            CHECK_XRCMD(xrGetInputSourceLocalizedName(m_session, &nameInfo, 0, &size, nullptr));
            if (size < 1) {
                continue;
            }
            std::vector<char> grabSource(size);
            CHECK_XRCMD(xrGetInputSourceLocalizedName(m_session, &nameInfo, uint32_t(grabSource.size()), &size, grabSource.data()));
            if (!sourceName.empty()) {
                sourceName += " and ";
            }
            sourceName += "'";
            sourceName += std::string(grabSource.data(), size - 1);
            sourceName += "'";
        }

        Log::Write(Log::Level::Info, Fmt("%s action is bound to %s", actionName.c_str(), ((!sourceName.empty()) ? sourceName.c_str() : "nothing")));
    }

    bool IsSessionRunning() const override { return m_sessionRunning; }

    bool IsSessionFocused() const override { return m_sessionState == XR_SESSION_STATE_FOCUSED; }

    void PollActions() override {
        const XrActiveActionSet activeActionSet{m_input.actionSet, XR_NULL_PATH};
        XrActionsSyncInfo syncInfo{XR_TYPE_ACTIONS_SYNC_INFO};
        syncInfo.countActiveActionSets = 1;
        syncInfo.activeActionSets = &activeActionSet;
        CHECK_XRCMD(xrSyncActions(m_session, &syncInfo));

        // Get pose and grab action state and start haptic vibrate when hand is 90% squeezed.
        for (auto hand : {Side::LEFT, Side::RIGHT}) {
            IGraphicsPlugin::controllerInputAction input{};
            input.hand = hand;

            XrActionStateGetInfo getInfo{XR_TYPE_ACTION_STATE_GET_INFO};
            getInfo.subactionPath = m_input.handSubactionPath[hand];

            //menu button
            getInfo.action = m_input.menuAction;
            XrActionStateBoolean homeValue{XR_TYPE_ACTION_STATE_BOOLEAN};
            CHECK_XRCMD(xrGetActionStateBoolean(m_session, &getInfo, &homeValue));
            if (homeValue.isActive == XR_TRUE) {
                if(homeValue.changedSinceLastSync == XR_TRUE) {
                    if(homeValue.currentState == XR_TRUE) {
                        Log::Write(Log::Level::Error, Fmt("pico keyevent menu button pressed %d xxx", hand));
                    } else{
                        Log::Write(Log::Level::Error, Fmt("pico keyevent menu button released %d xxx", hand));
                    }
                }
            }

            // joystick click
            getInfo.action = m_input.joystickClickAction;
            XrActionStateBoolean joystickClickValue{XR_TYPE_ACTION_STATE_BOOLEAN};
            CHECK_XRCMD(xrGetActionStateBoolean(m_session, &getInfo, &joystickClickValue));
            if ((joystickClickValue.isActive == XR_TRUE) && (joystickClickValue.changedSinceLastSync == XR_TRUE)) {
                if(joystickClickValue.currentState == XR_TRUE) {
                    Log::Write(Log::Level::Error, Fmt("pico keyevent joystickClick pressed %d",hand));
                    input.stickPressed = true;
                } else {
                    Log::Write(Log::Level::Error, Fmt("pico keyevent joystickClick released %d",hand));
                }
            }

            // joystick touch
            getInfo.action = m_input.joystickTouchAction;
            XrActionStateBoolean joystickTouch{XR_TYPE_ACTION_STATE_BOOLEAN};
            CHECK_XRCMD(xrGetActionStateBoolean(m_session, &getInfo, &joystickTouch));
            if (joystickTouch.isActive == XR_TRUE) {
                if (joystickTouch.changedSinceLastSync == XR_TRUE && joystickTouch.currentState == XR_TRUE) {
                    Log::Write(Log::Level::Error, Fmt("pico keyevent joystickTouch click %d", hand));
                }
            }

            //joystick x/y
            getInfo.action = m_input.joystickAction;
            XrActionStateVector2f joystickValue{XR_TYPE_ACTION_STATE_VECTOR2F};
            CHECK_XRCMD(xrGetActionStateVector2f(m_session, &getInfo, &joystickValue));
            if (joystickValue.isActive == XR_TRUE) {
                input.x = joystickValue.currentState.x;
                input.y = joystickValue.currentState.y;
            }

            //trigger value
            getInfo.action = m_input.triggerAction;
            XrActionStateFloat triggerValue{XR_TYPE_ACTION_STATE_FLOAT};
            CHECK_XRCMD(xrGetActionStateFloat(m_session, &getInfo, &triggerValue));
            if (triggerValue.isActive == XR_TRUE) {
                //triggerValue.currentState;
            }

            // trigger touch
            getInfo.action = m_input.triggerTouchAction;
            XrActionStateBoolean TriggerTouch{XR_TYPE_ACTION_STATE_BOOLEAN};
            CHECK_XRCMD(xrGetActionStateBoolean(m_session, &getInfo, &TriggerTouch));
            if (TriggerTouch.isActive == XR_TRUE) {
                if (TriggerTouch.changedSinceLastSync == XR_TRUE && TriggerTouch.currentState == XR_TRUE) {
                    Log::Write(Log::Level::Error, Fmt("pico keyevent TriggerTouch hand:%d", hand));
                }
            }

            // grip click
            getInfo.action = m_input.gripClickAction;
            XrActionStateBoolean gripClick{XR_TYPE_ACTION_STATE_BOOLEAN};
            CHECK_XRCMD(xrGetActionStateBoolean(m_session, &getInfo, &gripClick));
            if ((gripClick.isActive == XR_TRUE) && (gripClick.changedSinceLastSync == XR_TRUE)) {
                if(gripClick.currentState == XR_TRUE) {
                    Log::Write(Log::Level::Error, Fmt("pico keyevent grip click pressed %d", hand));
                } else{
                    Log::Write(Log::Level::Error, Fmt("pico keyevent grip click released %d", hand));
                }
            }

            // grip value
            getInfo.action = m_input.gripValueAction;
            XrActionStateFloat gripValue{XR_TYPE_ACTION_STATE_FLOAT};
            CHECK_XRCMD(xrGetActionStateFloat(m_session, &getInfo, &gripValue));
            if (gripValue.isActive == XR_TRUE) {
                //gripValue.currentState;
            }
           
            // A button
            getInfo.action = m_input.AAction;
            XrActionStateBoolean AValue{XR_TYPE_ACTION_STATE_BOOLEAN};
            CHECK_XRCMD(xrGetActionStateBoolean(m_session, &getInfo, &AValue));
            if ((AValue.isActive == XR_TRUE) && (AValue.changedSinceLastSync == XR_TRUE)) {
                if(AValue.currentState == XR_TRUE) {
                    Log::Write(Log::Level::Error, Fmt("pico keyevent A button pressed %d", hand));
                    input.aPressed = true;
                }
            }

            // B button
            getInfo.action = m_input.BAction;
            XrActionStateBoolean BValue{XR_TYPE_ACTION_STATE_BOOLEAN};
            CHECK_XRCMD(xrGetActionStateBoolean(m_session, &getInfo, &BValue));
            if ((BValue.isActive == XR_TRUE) && (BValue.changedSinceLastSync == XR_TRUE)) {
                if(BValue.currentState == XR_TRUE) {
                    Log::Write(Log::Level::Error, Fmt("pico keyevent B button pressed %d", hand));
                    if (hand == Side::RIGHT) {
                        RequestExitPlayback();
                    }
                    input.bPressed = true;
                }
            }

            // X button
            getInfo.action = m_input.XAction;
            XrActionStateBoolean XValue{XR_TYPE_ACTION_STATE_BOOLEAN};
            CHECK_XRCMD(xrGetActionStateBoolean(m_session, &getInfo, &XValue));
            if ((XValue.isActive == XR_TRUE) && (XValue.changedSinceLastSync == XR_TRUE)) {
                if(XValue.currentState == XR_TRUE) {
                    Log::Write(Log::Level::Error, Fmt("pico keyevent X button pressed %d", hand));
                    input.xPressed = true;
                }
            }

            // Y button
            getInfo.action = m_input.YAction;
            XrActionStateBoolean YValue{XR_TYPE_ACTION_STATE_BOOLEAN};
            CHECK_XRCMD(xrGetActionStateBoolean(m_session, &getInfo, &YValue));
            if ((YValue.isActive == XR_TRUE) && (YValue.changedSinceLastSync == XR_TRUE)) {
                if(YValue.currentState == XR_TRUE) {
                    Log::Write(Log::Level::Error, Fmt("pico keyevent Y button pressed %d", hand));
                    input.yPressed = true;
                }
            }

            getInfo.action = m_input.triggerAction;
            XrActionStateFloat trigValState{XR_TYPE_ACTION_STATE_FLOAT};
            CHECK_XRCMD(xrGetActionStateFloat(m_session, &getInfo, &trigValState));
            if (trigValState.isActive == XR_TRUE) {
                input.triggerValue = trigValState.currentState;
                const bool down = trigValState.currentState > 0.7f;
                if (down && !m_triggerWasDown[hand]) {
                    input.triggerPressed = true;
                    Log::Write(Log::Level::Error, Fmt("pico keyevent trigger pressed %d", hand));
                }
                m_triggerWasDown[hand] = down;
            }

            m_graphicsPlugin->SetInputAction(hand, input);
        }

        // HUD prev/next sets this after the previous frame's UpdateHudInteraction.
        if (m_graphicsPlugin->ConsumeExitPlaybackRequest()) {
            RequestExitPlayback();
        }
    }

    void DestroyVideoEquirectSwapchains() {
        for (Swapchain& sc : m_videoEquirectSwapchains) {
            if (sc.handle != XR_NULL_HANDLE) {
                xrDestroySwapchain(sc.handle);
            }
        }
        m_videoEquirectSwapchains.clear();
        m_videoEquirectImages.clear();
        m_useVideoEquirect = false;
    }

    bool CreateVideoEquirectSwapchains(int videoWidth, int videoHeight) {
        DestroyVideoEquirectSwapchains();
        if (!m_hasEquirect2Ext || !m_graphicsPlugin->WantsVideoEquirectLayer()) {
            return false;
        }
        if (m_session == XR_NULL_HANDLE || m_colorSwapchainFormat < 0) {
            return false;
        }

        // 2880 ≈ 15 ppd @ 190° — sharp enough with MQSR; 3072×2 caused Launcher ANR
        // from GPU memory thrashing on exit. Fall back if create fails.
        auto clampDim = [&](uint32_t v, uint32_t cap) {
            v = std::max(v, 1u);
            v = std::min(v, cap);
            if (m_maxSwapchainWidth > 0) v = std::min(v, m_maxSwapchainWidth);
            if (m_maxSwapchainHeight > 0) v = std::min(v, m_maxSwapchainHeight);
            return v;
        };

        const uint32_t srcW = (uint32_t)std::max(videoWidth, 1);
        const uint32_t srcH = (uint32_t)std::max(videoHeight, 1);
        const uint32_t tryCaps[] = {2880u, 2560u, 2048u};

        auto tryCreatePair = [&](uint32_t w, uint32_t h) -> bool {
            DestroyVideoEquirectSwapchains();
            for (int eye = 0; eye < Side::COUNT; eye++) {
                XrSwapchainCreateInfo swapchainCreateInfo{XR_TYPE_SWAPCHAIN_CREATE_INFO};
                swapchainCreateInfo.arraySize = 1;
                swapchainCreateInfo.format = m_colorSwapchainFormat;
                swapchainCreateInfo.width = w;
                swapchainCreateInfo.height = h;
                swapchainCreateInfo.mipCount = 1;
                swapchainCreateInfo.faceCount = 1;
                swapchainCreateInfo.sampleCount = 1;
                swapchainCreateInfo.usageFlags = XR_SWAPCHAIN_USAGE_SAMPLED_BIT | XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;

                Swapchain swapchain{};
                swapchain.width = (int32_t)w;
                swapchain.height = (int32_t)h;
                XrResult cr = xrCreateSwapchain(m_session, &swapchainCreateInfo, &swapchain.handle);
                if (XR_FAILED(cr)) {
                    Log::Write(Log::Level::Warning, Fmt("video equirect create fail eye=%d %dx%d res=%d", eye, w, h, cr));
                    DestroyVideoEquirectSwapchains();
                    return false;
                }

                uint32_t imageCount = 0;
                XrResult er = xrEnumerateSwapchainImages(swapchain.handle, 0, &imageCount, nullptr);
                if (XR_FAILED(er) || imageCount == 0) {
                    xrDestroySwapchain(swapchain.handle);
                    DestroyVideoEquirectSwapchains();
                    return false;
                }
                std::vector<XrSwapchainImageBaseHeader*> images =
                    m_graphicsPlugin->AllocateSwapchainImageStructs(imageCount, swapchainCreateInfo);
                er = xrEnumerateSwapchainImages(swapchain.handle, imageCount, &imageCount, images[0]);
                if (XR_FAILED(er)) {
                    xrDestroySwapchain(swapchain.handle);
                    DestroyVideoEquirectSwapchains();
                    return false;
                }

                m_videoEquirectSwapchains.push_back(swapchain);
                m_videoEquirectImages[swapchain.handle] = std::move(images);
            }
            Log::Write(Log::Level::Info, Fmt("video equirect layers %dx%d (src %dx%d)", w, h, srcW, srcH));
            return m_videoEquirectSwapchains.size() == Side::COUNT;
        };

        for (uint32_t cap : tryCaps) {
            uint32_t w = clampDim(srcW, cap);
            uint32_t h = clampDim(srcH, cap);
            // Never go below ~1440 if the runtime allows — too soft for Quest 3.
            const uint32_t minDim = std::min(1440u, cap);
            if (w < minDim) w = clampDim(minDim, cap);
            if (h < minDim) h = clampDim(minDim, cap);
            if (tryCreatePair(w, h)) {
                m_useVideoEquirect = true;
                return true;
            }
        }

        m_useVideoEquirect = false;
        return false;
    }

    void RenderFrame() override {
        CHECK(m_session != XR_NULL_HANDLE);

        XrFrameWaitInfo frameWaitInfo{XR_TYPE_FRAME_WAIT_INFO};
        XrFrameState frameState{XR_TYPE_FRAME_STATE};
        CHECK_XRCMD(xrWaitFrame(m_session, &frameWaitInfo, &frameState));

        XrFrameBeginInfo frameBeginInfo{XR_TYPE_FRAME_BEGIN_INFO};
        CHECK_XRCMD(xrBeginFrame(m_session, &frameBeginInfo));

        std::vector<XrCompositionLayerBaseHeader*> layers;
        XrCompositionLayerProjection layer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
        std::vector<XrCompositionLayerProjectionView> projectionLayerViews;
        XrCompositionLayerEquirect2KHR equirectLayers[Side::COUNT]{};
        XrCompositionLayerSettingsFB equirectSettings[Side::COUNT]{};

        if (frameState.shouldRender == XR_TRUE) {
            if (m_useVideoEquirect) {
                if (RenderEquirectVideoLayers(frameState.predictedDisplayTime, equirectLayers, equirectSettings, projectionLayerViews,
                                              layer)) {
                    for (int eye = 0; eye < Side::COUNT; eye++) {
                        layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader*>(&equirectLayers[eye]));
                    }
                    layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader*>(&layer));
                }
            } else if (RenderLayer(frameState.predictedDisplayTime, projectionLayerViews, layer)) {
                if (m_hasLayerSettingsExt) {
                    m_layerSettings = {XR_TYPE_COMPOSITION_LAYER_SETTINGS_FB};
                    m_layerSettings.layerFlags = XR_COMPOSITION_LAYER_SETTINGS_QUALITY_SUPER_SAMPLING_BIT_FB |
                                                 XR_COMPOSITION_LAYER_SETTINGS_QUALITY_SHARPENING_BIT_FB;
                    layer.next = &m_layerSettings;
                }
                layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader*>(&layer));
            }
        }

        XrFrameEndInfo frameEndInfo{XR_TYPE_FRAME_END_INFO};
        frameEndInfo.displayTime = frameState.predictedDisplayTime;
        frameEndInfo.environmentBlendMode = m_options.Parsed.EnvironmentBlendMode;
        frameEndInfo.layerCount = (uint32_t)layers.size();
        frameEndInfo.layers = layers.data();
        CHECK_XRCMD(xrEndFrame(m_session, &frameEndInfo));
    }

    bool RenderEquirectVideoLayers(XrTime predictedDisplayTime, XrCompositionLayerEquirect2KHR equirectLayers[Side::COUNT],
                                   XrCompositionLayerSettingsFB equirectSettings[Side::COUNT],
                                   std::vector<XrCompositionLayerProjectionView>& projectionLayerViews,
                                   XrCompositionLayerProjection& hudLayer) {
        XrViewState viewState{XR_TYPE_VIEW_STATE};
        uint32_t viewCapacityInput = (uint32_t)m_views.size();
        uint32_t viewCountOutput = 0;

        XrViewLocateInfo viewLocateInfo{XR_TYPE_VIEW_LOCATE_INFO};
        viewLocateInfo.viewConfigurationType = m_options.Parsed.ViewConfigType;
        viewLocateInfo.displayTime = predictedDisplayTime;
        viewLocateInfo.space = m_appSpace;

        XrResult res = xrLocateViews(m_session, &viewLocateInfo, &viewState, viewCapacityInput, &viewCountOutput, m_views.data());
        CHECK_XRRESULT(res, "xrLocateViews");
        if ((viewState.viewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT) == 0 ||
            (viewState.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT) == 0) {
            return false;
        }
        CHECK(viewCountOutput == viewCapacityInput);
        CHECK(viewCountOutput == m_swapchains.size());
        CHECK(m_videoEquirectSwapchains.size() == Side::COUNT);

        // HUD aim / interaction (same as projection path).
        {
            XrPosef aimPose[Side::COUNT]{};
            bool aimValid[Side::COUNT]{false, false};
            for (auto hand : {Side::LEFT, Side::RIGHT}) {
                XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
                const XrResult lr = xrLocateSpace(m_input.aimSpace[hand], m_appSpace, predictedDisplayTime, &loc);
                if (XR_SUCCEEDED(lr) &&
                    (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0 &&
                    (loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) != 0) {
                    aimPose[hand] = loc.pose;
                    aimValid[hand] = true;
                }
            }
            XrPosef hudView = m_views[0].pose;
            XrFovf hudFov = m_views[0].fov;
            if (viewCountOutput > 1) {
                hudView.position.x = (m_views[0].pose.position.x + m_views[1].pose.position.x) * 0.5f;
                hudView.position.y = (m_views[0].pose.position.y + m_views[1].pose.position.y) * 0.5f;
                hudView.position.z = (m_views[0].pose.position.z + m_views[1].pose.position.z) * 0.5f;
                hudView.orientation = m_views[0].pose.orientation;
            }
            m_graphicsPlugin->UpdateHudInteraction(hudView, hudFov, aimPose, aimValid, Side::COUNT);
        }

        m_graphicsPlugin->UpdateVideoTextures();

        constexpr float kHalfFovDeg = 95.f;
        constexpr float kDeg2Rad = 0.01745329251f;
        const float centralH = (kHalfFovDeg * 2.f) * kDeg2Rad;
        const float upperV = kHalfFovDeg * kDeg2Rad;
        const float lowerV = -kHalfFovDeg * kDeg2Rad;

        // Follow head position so the sphere stays around the viewer; orientation stays world-locked.
        XrPosef spherePose = Math::Pose::Identity();
        spherePose.position = m_views[0].pose.position;
        if (viewCountOutput > 1) {
            spherePose.position.x = (m_views[0].pose.position.x + m_views[1].pose.position.x) * 0.5f;
            spherePose.position.y = (m_views[0].pose.position.y + m_views[1].pose.position.y) * 0.5f;
            spherePose.position.z = (m_views[0].pose.position.z + m_views[1].pose.position.z) * 0.5f;
        }

        for (int eye = 0; eye < Side::COUNT; eye++) {
            const Swapchain& vsc = m_videoEquirectSwapchains[eye];
            XrSwapchainImageAcquireInfo acquireInfo{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
            uint32_t imageIndex = 0;
            CHECK_XRCMD(xrAcquireSwapchainImage(vsc.handle, &acquireInfo, &imageIndex));
            XrSwapchainImageWaitInfo waitInfo{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
            waitInfo.timeout = XR_INFINITE_DURATION;
            CHECK_XRCMD(xrWaitSwapchainImage(vsc.handle, &waitInfo));

            const XrSwapchainImageBaseHeader* image = m_videoEquirectImages[vsc.handle][imageIndex];
            m_graphicsPlugin->RenderVideoEquirectEye(eye, image, m_colorSwapchainFormat, vsc.width, vsc.height);

            XrSwapchainImageReleaseInfo releaseInfo{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
            CHECK_XRCMD(xrReleaseSwapchainImage(vsc.handle, &releaseInfo));

            equirectLayers[eye] = {XR_TYPE_COMPOSITION_LAYER_EQUIRECT2_KHR};
            equirectLayers[eye].layerFlags = 0;
            equirectLayers[eye].space = m_appSpace;
            equirectLayers[eye].eyeVisibility = (eye == Side::LEFT) ? XR_EYE_VISIBILITY_LEFT : XR_EYE_VISIBILITY_RIGHT;
            equirectLayers[eye].subImage.swapchain = vsc.handle;
            equirectLayers[eye].subImage.imageRect.offset = {0, 0};
            equirectLayers[eye].subImage.imageRect.extent = {vsc.width, vsc.height};
            equirectLayers[eye].pose = spherePose;
            equirectLayers[eye].radius = 0.f;  // infinite / skybox-style
            equirectLayers[eye].centralHorizontalAngle = centralH;
            equirectLayers[eye].upperVerticalAngle = upperV;
            equirectLayers[eye].lowerVerticalAngle = lowerV;

            if (m_hasLayerSettingsExt) {
                equirectSettings[eye] = {XR_TYPE_COMPOSITION_LAYER_SETTINGS_FB};
                equirectSettings[eye].layerFlags = XR_COMPOSITION_LAYER_SETTINGS_QUALITY_SUPER_SAMPLING_BIT_FB |
                                                   XR_COMPOSITION_LAYER_SETTINGS_QUALITY_SHARPENING_BIT_FB;
                equirectLayers[eye].next = &equirectSettings[eye];
            }
        }

        // Transparent projection layer for HUD / rays on top.
        projectionLayerViews.resize(viewCountOutput);
        for (uint32_t i = 0; i < viewCountOutput; i++) {
            const Swapchain viewSwapchain = m_swapchains[i];
            XrSwapchainImageAcquireInfo acquireInfo{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
            uint32_t swapchainImageIndex = 0;
            CHECK_XRCMD(xrAcquireSwapchainImage(viewSwapchain.handle, &acquireInfo, &swapchainImageIndex));
            XrSwapchainImageWaitInfo waitInfo{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
            waitInfo.timeout = XR_INFINITE_DURATION;
            CHECK_XRCMD(xrWaitSwapchainImage(viewSwapchain.handle, &waitInfo));

            projectionLayerViews[i] = {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};
            projectionLayerViews[i].pose = m_views[i].pose;
            projectionLayerViews[i].fov = m_views[i].fov;
            projectionLayerViews[i].subImage.swapchain = viewSwapchain.handle;
            projectionLayerViews[i].subImage.imageRect.offset = {0, 0};
            projectionLayerViews[i].subImage.imageRect.extent = {viewSwapchain.width, viewSwapchain.height};

            const XrSwapchainImageBaseHeader* const swapchainImage = m_swapchainImages[viewSwapchain.handle][swapchainImageIndex];
            m_graphicsPlugin->RenderHudOnly(projectionLayerViews[i], swapchainImage, m_colorSwapchainFormat, (int)i);

            XrSwapchainImageReleaseInfo releaseInfo{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
            CHECK_XRCMD(xrReleaseSwapchainImage(viewSwapchain.handle, &releaseInfo));
        }

        m_graphicsPlugin->EndVideoFrame();

        hudLayer = {XR_TYPE_COMPOSITION_LAYER_PROJECTION};
        hudLayer.space = m_appSpace;
        hudLayer.layerFlags =
            XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT | XR_COMPOSITION_LAYER_UNPREMULTIPLIED_ALPHA_BIT;
        hudLayer.viewCount = (uint32_t)projectionLayerViews.size();
        hudLayer.views = projectionLayerViews.data();
        return true;
    }

    bool RenderLayer(XrTime predictedDisplayTime, std::vector<XrCompositionLayerProjectionView>& projectionLayerViews,
                     XrCompositionLayerProjection& layer) {
        XrResult res;

        XrViewState viewState{XR_TYPE_VIEW_STATE};
        uint32_t viewCapacityInput = (uint32_t)m_views.size();
        uint32_t viewCountOutput;

        XrViewLocateInfo viewLocateInfo{XR_TYPE_VIEW_LOCATE_INFO};
        viewLocateInfo.viewConfigurationType = m_options.Parsed.ViewConfigType;
        viewLocateInfo.displayTime = predictedDisplayTime;
        viewLocateInfo.space = m_appSpace;

        res = xrLocateViews(m_session, &viewLocateInfo, &viewState, viewCapacityInput, &viewCountOutput, m_views.data());
        CHECK_XRRESULT(res, "xrLocateViews");
        if ((viewState.viewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT) == 0 ||
            (viewState.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT) == 0) {
            return false;  // There is no valid tracking poses for the views.
        }

        CHECK(viewCountOutput == viewCapacityInput);
        CHECK(viewCountOutput == m_configViews.size());
        CHECK(viewCountOutput == m_swapchains.size());

        projectionLayerViews.resize(viewCountOutput);

        // HUD aim hit-test against head-locked progress/volume bars.
        {
            XrPosef aimPose[Side::COUNT]{};
            bool aimValid[Side::COUNT]{false, false};
            for (auto hand : {Side::LEFT, Side::RIGHT}) {
                XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
                const XrResult lr = xrLocateSpace(m_input.aimSpace[hand], m_appSpace, predictedDisplayTime, &loc);
                if (XR_SUCCEEDED(lr) &&
                    (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0 &&
                    (loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) != 0) {
                    aimPose[hand] = loc.pose;
                    aimValid[hand] = true;
                }
            }
            XrPosef hudView = m_views[0].pose;
            XrFovf hudFov = m_views[0].fov;
            if (viewCountOutput > 1) {
                hudView.position.x = (m_views[0].pose.position.x + m_views[1].pose.position.x) * 0.5f;
                hudView.position.y = (m_views[0].pose.position.y + m_views[1].pose.position.y) * 0.5f;
                hudView.position.z = (m_views[0].pose.position.z + m_views[1].pose.position.z) * 0.5f;
                hudView.orientation = m_views[0].pose.orientation;
            }
            m_graphicsPlugin->UpdateHudInteraction(hudView, hudFov, aimPose, aimValid, Side::COUNT);
        }

        m_graphicsPlugin->UpdateVideoTextures();

        // Render view to the appropriate part of the swapchain image.
        for (uint32_t i = 0; i < viewCountOutput; i++) {
            // Each view has a separate swapchain which is acquired, rendered to, and released.
            const Swapchain viewSwapchain = m_swapchains[i];

            XrSwapchainImageAcquireInfo acquireInfo{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};

            uint32_t swapchainImageIndex;
            CHECK_XRCMD(xrAcquireSwapchainImage(viewSwapchain.handle, &acquireInfo, &swapchainImageIndex));

            XrSwapchainImageWaitInfo waitInfo{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
            waitInfo.timeout = XR_INFINITE_DURATION;
            CHECK_XRCMD(xrWaitSwapchainImage(viewSwapchain.handle, &waitInfo));

            projectionLayerViews[i] = {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};
            projectionLayerViews[i].pose = m_views[i].pose;
            projectionLayerViews[i].fov = m_views[i].fov;
            projectionLayerViews[i].subImage.swapchain = viewSwapchain.handle;
            projectionLayerViews[i].subImage.imageRect.offset = {0, 0};
            projectionLayerViews[i].subImage.imageRect.extent = {viewSwapchain.width, viewSwapchain.height};

            const XrSwapchainImageBaseHeader* const swapchainImage = m_swapchainImages[viewSwapchain.handle][swapchainImageIndex];
            m_graphicsPlugin->RenderView(projectionLayerViews[i], swapchainImage, m_colorSwapchainFormat,
                                         nullptr, (int32_t)i);

            XrSwapchainImageReleaseInfo releaseInfo{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
            CHECK_XRCMD(xrReleaseSwapchainImage(viewSwapchain.handle, &releaseInfo));
        }

        m_graphicsPlugin->EndVideoFrame();

        layer.space = m_appSpace;
        layer.layerFlags = m_options.Parsed.EnvironmentBlendMode == XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND
                         ? XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT | XR_COMPOSITION_LAYER_UNPREMULTIPLIED_ALPHA_BIT
                         : 0;
        layer.viewCount = (uint32_t)projectionLayerViews.size();
        layer.views = projectionLayerViews.data();
        return true;
    }

    JNIEnv* GetJniEnv() {
        if (!m_options.Vm || !m_options.Activity) return nullptr;
        JNIEnv* env = nullptr;
        if (m_options.Vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
            if (m_options.Vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return nullptr;
        }
        return env;
    }

    void ApplyResumePrefs() {
        JNIEnv* env = GetJniEnv();
        if (!env || !m_options.Activity || !m_player || !m_graphicsPlugin) return;
        jobject act = m_options.Activity;
        jclass cls = env->GetObjectClass(act);
        if (!cls) return;

        jmethodID getColor = env->GetMethodID(cls, "getColorPrefs", "()[F");
        if (getColor) {
            jfloatArray arr = (jfloatArray)env->CallObjectMethod(act, getColor);
            if (env->ExceptionCheck()) {
                env->ExceptionClear();
            } else if (arr) {
                jsize n = env->GetArrayLength(arr);
                if (n >= 6) {
                    jfloat vals[6]{};
                    env->GetFloatArrayRegion(arr, 0, 6, vals);
                    m_graphicsPlugin->SetColorKnobs((int)vals[0], vals[1], vals[2], vals[3], vals[4], vals[5] >= 0.5f);
                    Log::Write(Log::Level::Info,
                               Fmt("resume color mode=%d exp=%.3f con=%.3f gam=%.3f sat=%.3f lim=%d", (int)vals[0],
                                   vals[1], vals[2], vals[3], vals[4], vals[5] >= 0.5f ? 1 : 0));
                }
                env->DeleteLocalRef(arr);
            }
        }

        jmethodID getVol = env->GetMethodID(cls, "getPlaybackVolume", "()F");
        if (getVol) {
            jfloat vol = env->CallFloatMethod(act, getVol);
            if (env->ExceptionCheck()) {
                env->ExceptionClear();
            } else {
                m_player->setVolume(vol);
                Log::Write(Log::Level::Info, Fmt("resume volume %.2f", vol));
            }
        }

        jmethodID getPos = env->GetMethodID(cls, "getResumePositionUs", "()J");
        if (getPos) {
            jlong pos = env->CallLongMethod(act, getPos);
            if (env->ExceptionCheck()) {
                env->ExceptionClear();
            } else if (pos > 0) {
                m_player->seekToUs((int64_t)pos);
                Log::Write(Log::Level::Info, Fmt("resume seek to %lld us", (long long)pos));
            }
        }
        env->DeleteLocalRef(cls);
    }

    void SavePlaybackPrefs() {
        if (m_prefsSaved || !m_player || !m_graphicsPlugin) return;
        JNIEnv* env = GetJniEnv();
        if (!env || !m_options.Activity) return;
        jobject act = m_options.Activity;
        jclass cls = env->GetObjectClass(act);
        if (!cls) return;
        jmethodID save = env->GetMethodID(cls, "savePlaybackState", "(JJIFFFFZ)V");
        if (!save) {
            env->DeleteLocalRef(cls);
            return;
        }
        int mode = 0;
        float exp = 1.f, con = 1.f, gam = 1.f, sat = 1.f;
        bool lim = false;
        m_graphicsPlugin->GetColorKnobs(mode, exp, con, gam, sat, lim);
        const int64_t pos = m_player->getPositionUs();
        const int64_t dur = m_player->getDurationUs();
        env->CallVoidMethod(act, save, (jlong)pos, (jlong)dur, (jint)mode, (jfloat)exp, (jfloat)con, (jfloat)gam,
                            (jfloat)sat, lim ? JNI_TRUE : JNI_FALSE);
        if (env->ExceptionCheck()) env->ExceptionClear();
        env->DeleteLocalRef(cls);
        m_prefsSaved = true;
    }

    bool StartPlayer() override {
        bool photo = false;
        if (JNIEnv* env = GetJniEnv()) {
            if (m_options.Activity) {
                jclass cls = env->GetObjectClass(m_options.Activity);
                if (cls) {
                    jmethodID mid = env->GetMethodID(cls, "isPhotoMode", "()Z");
                    if (mid) {
                        photo = env->CallBooleanMethod(m_options.Activity, mid) == JNI_TRUE;
                        if (env->ExceptionCheck()) {
                            env->ExceptionClear();
                            photo = false;
                        }
                    }
                    env->DeleteLocalRef(cls);
                }
            }
        }
        if (photo) {
            m_player = nullptr;
            m_graphicsPlugin->SetPhotoMode(true);
            m_videoWidth = 16;
            m_videoHeight = 16;
            m_graphicsPlugin->SetVideoWidthHeight(m_videoWidth, m_videoHeight);
            if (!m_graphicsPlugin->CreateVideoSurfaces(m_videoWidth, m_videoHeight)) {
                Log::Write(Log::Level::Error, "CreateVideoSurfaces failed for photo");
                return false;
            }
            m_prefsSaved = true;
            if (JNIEnv* env = GetJniEnv()) {
                if (m_options.Activity) {
                    jclass cls = env->GetObjectClass(m_options.Activity);
                    if (cls) {
                        jmethodID mid = env->GetMethodID(cls, "beginPhotoBrowse", "()V");
                        if (mid) {
                            env->CallVoidMethod(m_options.Activity, mid);
                            if (env->ExceptionCheck()) env->ExceptionClear();
                        }
                        env->DeleteLocalRef(cls);
                    }
                }
            }
            Log::Write(Log::Level::Info, Fmt("photo browse mode=%s", m_options.VideoMode.c_str()));
            return true;
        }
        m_graphicsPlugin->SetPhotoMode(false);
        m_player = new CPlayer();
        if (m_player == nullptr) {
            Log::Write(Log::Level::Error, Fmt("new CPlayer error"));
            return false;
        }
        bool ok = false;
        if (m_options.VideoFd >= 0) {
            Log::Write(Log::Level::Info, Fmt("open osv from fd=%d", m_options.VideoFd));
            ok = m_player->setDataSourceFd(m_options.VideoFd, 0, -1, m_videoWidth, m_videoHeight);
        } else {
            Log::Write(Log::Level::Info, Fmt("open osv from path=%s", m_options.VideoFileName.c_str()));
            ok = m_player->setDataSource(m_options.VideoFileName.c_str(), m_videoWidth, m_videoHeight);
        }
        if (!ok) {
            Log::Write(Log::Level::Error, "failed to open osv file");
            return false;
        }
        // Authoritative coded size from MediaExtractor — correct probe misses on ~2:1 SBS.
        m_graphicsPlugin->ReclassifyVideoModeBySize(m_videoWidth, m_videoHeight);
        if (m_options.VideoMode == "190-FISHEYE" || m_options.VideoMode == "200-FISHEYE-TB") {
            OsvStabStart(m_options.Vm, m_options.Activity, m_player->getDurationUs());
        }
        if (JNIEnv* env = GetJniEnv()) {
            if (m_options.Activity) {
                jclass cls = env->GetObjectClass(m_options.Activity);
                if (cls) {
                    jmethodID mid = env->GetMethodID(cls, "setMediaDurationUs", "(J)V");
                    if (mid) {
                        env->CallVoidMethod(m_options.Activity, mid, (jlong)m_player->getDurationUs());
                        if (env->ExceptionCheck()) env->ExceptionClear();
                    }
                    env->DeleteLocalRef(cls);
                }
            }
        }
        m_graphicsPlugin->SetVideoWidthHeight(m_videoWidth, m_videoHeight);
        if (!m_graphicsPlugin->CreateVideoSurfaces(m_videoWidth, m_videoHeight)) {
            Log::Write(Log::Level::Error, "CreateVideoSurfaces failed");
            return false;
        }
        if (CreateVideoEquirectSwapchains(m_videoWidth, m_videoHeight)) {
            Log::Write(Log::Level::Info, "using Equirect2 compositor layers for 190-FISHEYE");
        } else {
            Log::Write(Log::Level::Info, "Equirect2 video layers unavailable — projection path");
        }
        ANativeWindow* leftWin = m_graphicsPlugin->GetVideoWindow(0);
        ANativeWindow* rightWin = m_graphicsPlugin->GetVideoWindow(1);
        m_graphicsPlugin->SetPlayer(m_player);
        m_prefsSaved = false;
        ApplyResumePrefs();  // color before first frame; seek queued for worker
        m_player->start(leftWin, rightWin, m_graphicsPlugin->GetVideoSync());
        // Seek again after start so the worker loop picks it up (race with applySeek(0)).
        {
            JNIEnv* env = GetJniEnv();
            if (env && m_options.Activity) {
                jclass cls = env->GetObjectClass(m_options.Activity);
                if (cls) {
                    jmethodID getPos = env->GetMethodID(cls, "getResumePositionUs", "()J");
                    if (getPos) {
                        jlong pos = env->CallLongMethod(m_options.Activity, getPos);
                        if (!env->ExceptionCheck() && pos > 0) {
                            m_player->seekToUs((int64_t)pos);
                        }
                        if (env->ExceptionCheck()) env->ExceptionClear();
                    }
                    env->DeleteLocalRef(cls);
                }
            }
        }
        Log::Write(Log::Level::Error, Fmt("m_videoWidth:%d, m_videoHeight:%d", m_videoWidth, m_videoHeight));
        return true;
    }

    void RequestExitPlayback() override {
        if (m_requestExit) {
            return;  // idempotent — B + session EXITING both call this
        }
        // Persist progress/color while decoder is still alive.
        SavePlaybackPrefs();
        // Unblock decoder, stop codecs, drop heavy layers + surfaces ASAP so the
        // launcher process does not ANR under GPU memory pressure.
        m_graphicsPlugin->EndVideoFrame();
        if (m_player) {
            m_player->stop();
        }
        DestroyVideoEquirectSwapchains();
        m_graphicsPlugin->ReleaseVideoSurfaces();
        m_requestExit = true;
        if (m_session != XR_NULL_HANDLE && m_sessionRunning) {
            xrRequestExitSession(m_session);
        }
        m_sessionRunning = false;
    }

    bool IsUserExitRequested() const override { return m_requestExit; }

   private:
    Options m_options;
    std::shared_ptr<IPlatformPlugin> m_platformPlugin;
    std::shared_ptr<IGraphicsPlugin> m_graphicsPlugin;
    XrInstance m_instance{XR_NULL_HANDLE};
    XrSession m_session{XR_NULL_HANDLE};
    XrSpace m_appSpace{XR_NULL_HANDLE};
    XrSystemId m_systemId{XR_NULL_SYSTEM_ID};

    std::vector<XrViewConfigurationView> m_configViews;
    std::vector<Swapchain> m_swapchains;
    std::map<XrSwapchain, std::vector<XrSwapchainImageBaseHeader*>> m_swapchainImages;
    std::vector<XrView> m_views;
    int64_t m_colorSwapchainFormat{-1};

    // Application's current lifecycle state according to the runtime
    XrSessionState m_sessionState{XR_SESSION_STATE_UNKNOWN};
    bool m_sessionRunning{false};
    bool m_requestExit{false};
    bool m_hadFocusedSession{false};

    XrEventDataBuffer m_eventDataBuffer;
    InputState m_input;

    CPlayer* m_player{nullptr};
    bool m_prefsSaved{false};
    int32_t m_videoWidth{0};
    int32_t m_videoHeight{0};
    bool m_hasColorSpaceExt{false};
    bool m_hasLayerSettingsExt{false};
    bool m_hasEquirect2Ext{false};
    bool m_useVideoEquirect{false};
    uint32_t m_maxSwapchainWidth{0};
    uint32_t m_maxSwapchainHeight{0};
    std::vector<Swapchain> m_videoEquirectSwapchains;
    std::map<XrSwapchain, std::vector<XrSwapchainImageBaseHeader*>> m_videoEquirectImages;
    XrCompositionLayerSettingsFB m_layerSettings{XR_TYPE_COMPOSITION_LAYER_SETTINGS_FB};
};
}  // namespace

std::shared_ptr<IOpenXrProgram> CreateOpenXrProgram(const std::shared_ptr<Options>& options,
                                                    const std::shared_ptr<IPlatformPlugin>& platformPlugin,
                                                    const std::shared_ptr<IGraphicsPlugin>& graphicsPlugin) {
    return std::make_shared<OpenXrProgram>(options, platformPlugin, graphicsPlugin);
}
