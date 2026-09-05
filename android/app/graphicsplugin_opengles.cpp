// Copyright (c) 2017-2022 The Khronos Group Inc.
//
// SPDX-License-Identifier: Apache-2.0

#include "pch.h"
#include "common.h"
#include "geometry.h"
#include "graphicsplugin.h"
#include "options.h"

#ifdef XR_USE_GRAPHICS_API_OPENGL_ES

#include "common/gfxwrapper_opengl.h"
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <android/native_window_jni.h>
#include <cstring>
#include <cmath>
#include <algorithm>
#include <chrono>
#include <common/xr_linear.h>

namespace {
constexpr float DarkSlateGray[] = {0.01f, 0.01f, 0.01f, 1.0f};

// Head-locked HUD in NDC-ish space after perspective divide (x,y ≈ tan(angle)/tan(fov)).
// Placed in the lower-middle of the view (not near the chin/FOV edge).
constexpr float kHudProgressL = -0.70f;
constexpr float kHudProgressR = 0.50f;
constexpr float kHudProgressB = -0.42f;
constexpr float kHudProgressT = -0.30f;
constexpr float kHudVolumeL = 0.58f;
constexpr float kHudVolumeR = 0.70f;
constexpr float kHudVolumeB = -0.42f;
constexpr float kHudVolumeT = -0.02f;
constexpr int64_t kSeekStepUs = 10 * 1000000LL;
constexpr float kHudShowSeconds = 4.0f;

XrVector3f QuatRotate(const XrQuaternionf& q, const XrVector3f& v) {
    const XrVector3f u{q.x, q.y, q.z};
    const float s = q.w;
    const XrVector3f cross1{u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z, u.x * v.y - u.y * v.x};
    const XrVector3f cross2{u.y * cross1.z - u.z * cross1.y, u.z * cross1.x - u.x * cross1.z,
                            u.x * cross1.y - u.y * cross1.x};
    return XrVector3f{v.x + 2.f * (s * cross1.x + cross2.x), v.y + 2.f * (s * cross1.y + cross2.y),
                      v.z + 2.f * (s * cross1.z + cross2.z)};
}

XrQuaternionf QuatConjugate(const XrQuaternionf& q) {
    return XrQuaternionf{-q.x, -q.y, -q.z, q.w};
}

XrVector3f VecSub(const XrVector3f& a, const XrVector3f& b) {
    return XrVector3f{a.x - b.x, a.y - b.y, a.z - b.z};
}

static const char* s_vertexShader = R"_(
    #version 300 es
    layout(location = 0) in vec3 aPosition;
    layout(location = 1) in vec2 aTexCoord;
    uniform mat4 ModelViewProjection;
    out vec2 vTexCoord;
    out vec3 vObjPos;
    void main() {
        vTexCoord = aTexCoord;
        vObjPos = aPosition;
        gl_Position = ModelViewProjection * vec4(aPosition.x, aPosition.y, aPosition.z, 1.0);
    }
)_";

static const char* s_fragmentShader = R"_(
    #version 300 es
    #extension GL_OES_EGL_image_external_essl3 : enable
    #extension GL_OES_EGL_image_external : enable
    precision highp float;
    in vec2 vTexCoord;
    in vec3 vObjPos;
    uniform samplerExternalOES videoTex;
    uniform mat4 uTexMatrix;
    uniform int uFisheye;
    uniform int uColorMode;
    uniform int uLimited;
    uniform float uExposure;
    uniform float uContrast;
    uniform float uGamma;
    uniform float uSat;
    layout(location = 0) out vec4 outColor;

    // Pocket 3 D-Log M (Thatcher Freeman). 40% IRE -> 0.18 linear.
    float dlogmToLinear(float x) {
        const float xShift = -2.428226947784424;
        const float yShift = 0.9327186346054077;
        const float scale = 5.612990379333496;
        const float slope = 1.0151796340942383;
        const float slope2 = 1.8734303712844849;
        const float intercept = 0.5178895592689514;
        const float cut = 0.6034245491027832;
        const float midScale = 0.0145095;
        float tmp = exp2(x * scale + yShift) + xShift;
        float y = tmp < cut ? tmp * slope + intercept : tmp * slope2;
        return max(y * midScale, 0.0);
    }

    // DJI D-Log cinema (colour-science / X7 whitepaper).
    float dlogCinemaToLinear(float x) {
        return x <= 0.14 ? (x - 0.0929) / 6.025
                         : (pow(10.0, 3.89616 * x - 2.27752) - 0.0108) / 0.9892;
    }

    float rec709Oetf(float L) {
        L = max(L, 0.0);
        return L < 0.018 ? (4.5 * L) : (1.099 * pow(L, 0.45) - 0.099);
    }

    vec3 gradeLinear(vec3 lin) {
        lin = max(lin, vec3(0.0)) * uExposure;
        float c = max(uContrast, 0.05);
        lin = pow(max(lin, vec3(1e-5)) / 0.18, vec3(c)) * 0.18;
        float y = dot(lin, vec3(0.2126, 0.7152, 0.0722));
        return mix(vec3(y), lin, uSat);
    }

    vec3 encode709(vec3 lin) {
        return vec3(rec709Oetf(lin.r), rec709Oetf(lin.g), rec709Oetf(lin.b));
    }

    vec3 encode1886(vec3 lin) {
        return pow(clamp(lin, 0.0, 1.0), vec3(1.0 / 2.4));
    }

    vec3 applyColor(vec3 rgb) {
        if (uLimited != 0) {
            rgb = clamp((rgb - vec3(64.0 / 1023.0)) * (1023.0 / 876.0), 0.0, 1.0);
        }
        vec3 outRgb = rgb;
        if (uColorMode == 0 || uColorMode == 5) {
            outRgb = rgb;
        } else if (uColorMode == 4) {
            vec3 lin = vec3(dlogCinemaToLinear(rgb.r), dlogCinemaToLinear(rgb.g), dlogCinemaToLinear(rgb.b));
            outRgb = encode709(gradeLinear(max(lin, vec3(0.0))));
        } else {
            vec3 lin = vec3(dlogmToLinear(rgb.r), dlogmToLinear(rgb.g), dlogmToLinear(rgb.b));
            lin = gradeLinear(lin);
            if (uColorMode == 1) {
                outRgb = clamp(lin, 0.0, 1.0);
            } else if (uColorMode == 2) {
                outRgb = encode709(lin);
            } else {
                outRgb = encode1886(lin);
            }
        }
        return pow(max(outRgb, vec3(0.0)), vec3(max(uGamma, 0.05)));
    }

    void main() {
        vec2 uv = vTexCoord;
        if (uFisheye != 0) {
            vec3 dir = normalize(vObjPos);
            float theta = acos(clamp(-dir.z, -1.0, 1.0));
            float phi = atan(dir.y, dir.x);
            const float halfFov = 1.658062789;
            float r = theta / halfFov;
            if (r > 1.0) {
                outColor = vec4(0.0, 0.0, 0.0, 1.0);
                return;
            }
            uv = vec2(0.5) + 0.5 * r * vec2(cos(phi), sin(phi));
        }
        uv = (uTexMatrix * vec4(uv, 0.0, 1.0)).xy;
        outColor = vec4(clamp(applyColor(texture(videoTex, uv).rgb), 0.0, 1.0), 1.0);
    }
)_";

const GLfloat VERTICES_COORD[] = {
         // positions        //left textureCoords  //right textureCoords
         1.0f,  1.0f, 0.0f,    0.5f, 1.0f,       1.0f, 1.0f,  // top right  
         1.0f, -1.0f, 0.0f,    0.5f, 0.0f,       1.0f, 0.0f,  // bottom right 
        -1.0f, -1.0f, 0.0f,    0.0f, 0.0f,       0.5f, 0.0f,  // bottom left
        -1.0f,  1.0f, 0.0f,    0.0f, 1.0f,       0.5f, 1.0f   // top left
    };

const GLfloat VERTICES_COORD_OU[] = {  //over under
         // positions        //left textureCoords  //right textureCoords
         1.0f,  1.0f, 0.0f,    1.0f, 1.0f,       1.0f, 0.5f,  // top right  
         1.0f, -1.0f, 0.0f,    1.0f, 0.5f,       1.0f, 0.0f,  // bottom right 
        -1.0f, -1.0f, 0.0f,    0.0f, 0.5f,       0.0f, 0.0f,  // bottom left
        -1.0f,  1.0f, 0.0f,    0.0f, 1.0f,       0.0f, 0.5f   // top left
    };

const GLfloat VERTICES_COORD_2D[] = {
         // positions        // textureCoords
         1.0f,  1.0f, 0.0f,   1.0f, 1.0f,  // top right  
         1.0f, -1.0f, 0.0f,   1.0f, 0.0f,  // bottom right 
        -1.0f, -1.0f, 0.0f,   0.0f, 0.0f,  // bottom left
        -1.0f,  1.0f, 0.0f,   0.0f, 1.0f   // top left
    };

 const unsigned int s_indices[] = {
        0, 1, 3, // first triangle
        1, 2, 3  // second triangle
    };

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

struct OpenGLESGraphicsPlugin : public IGraphicsPlugin {
    OpenGLESGraphicsPlugin(const std::shared_ptr<Options>& options, const std::shared_ptr<IPlatformPlugin> /*unused*/&) {
        m_options = options;
    };

    OpenGLESGraphicsPlugin(const OpenGLESGraphicsPlugin&) = delete;
    OpenGLESGraphicsPlugin& operator=(const OpenGLESGraphicsPlugin&) = delete;
    OpenGLESGraphicsPlugin(OpenGLESGraphicsPlugin&&) = delete;
    OpenGLESGraphicsPlugin& operator=(OpenGLESGraphicsPlugin&&) = delete;

    ~OpenGLESGraphicsPlugin() override {
        ReleaseVideoSurfaces();
        if (m_swapchainFramebuffer != 0) {
            glDeleteFramebuffers(1, &m_swapchainFramebuffer);
        }
        if (m_program != 0) {
            glDeleteProgram(m_program);
        }
        if (m_vao != 0) {
            glDeleteVertexArrays(1, &m_vao);
        }

        for (auto& colorToDepth : m_colorToDepthMap) {
            if (colorToDepth.second != 0) {
                glDeleteTextures(1, &colorToDepth.second);
            }
        }
    }

    std::vector<std::string> GetInstanceExtensions() const override { return {XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME}; }

    ksGpuWindow window{};

    void DebugMessageCallback(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei length, const GLchar* message) {
        (void)source;
        (void)type;
        (void)id;
        (void)severity;
        Log::Write(Log::Level::Info, "GLES Debug: " + std::string(message, 0, length));
    }

    void InitializeDevice(XrInstance instance, XrSystemId systemId) override {
        // Extension function must be loaded by name
        PFN_xrGetOpenGLESGraphicsRequirementsKHR pfnGetOpenGLESGraphicsRequirementsKHR = nullptr;
        CHECK_XRCMD(xrGetInstanceProcAddr(instance, "xrGetOpenGLESGraphicsRequirementsKHR",
                                          reinterpret_cast<PFN_xrVoidFunction*>(&pfnGetOpenGLESGraphicsRequirementsKHR)));

        XrGraphicsRequirementsOpenGLESKHR graphicsRequirements{XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR};
        CHECK_XRCMD(pfnGetOpenGLESGraphicsRequirementsKHR(instance, systemId, &graphicsRequirements));

        // Initialize the gl extensions. Note we have to open a window.
        ksDriverInstance driverInstance{};
        ksGpuQueueInfo queueInfo{};
        ksGpuSurfaceColorFormat colorFormat{KS_GPU_SURFACE_COLOR_FORMAT_B8G8R8A8};
        ksGpuSurfaceDepthFormat depthFormat{KS_GPU_SURFACE_DEPTH_FORMAT_D24};
        ksGpuSampleCount sampleCount{KS_GPU_SAMPLE_COUNT_1};
        if (!ksGpuWindow_Create(&window, &driverInstance, &queueInfo, 0, colorFormat, depthFormat, sampleCount, 640, 480, false)) {
            THROW("Unable to create GL context");
        }

        GLint major = 0;
        GLint minor = 0;
        glGetIntegerv(GL_MAJOR_VERSION, &major);
        glGetIntegerv(GL_MINOR_VERSION, &minor);

        const XrVersion desiredApiVersion = XR_MAKE_VERSION(major, minor, 0);
        if (graphicsRequirements.minApiVersionSupported > desiredApiVersion) {
            THROW("Runtime does not support desired Graphics API and/or version");
        }

#if defined(XR_USE_PLATFORM_ANDROID)
        m_graphicsBinding.display = window.display;
        m_graphicsBinding.config = (EGLConfig)0;
        m_graphicsBinding.context = window.context.context;
#endif

        glEnable(GL_DEBUG_OUTPUT);
        glDebugMessageCallback(
            [](GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei length, const GLchar* message,
               const void* userParam) {
                ((OpenGLESGraphicsPlugin*)userParam)->DebugMessageCallback(source, type, id, severity, length, message);
            },
            this);

        InitializeResources();
    }

    void InitializeResources() {
        glGenFramebuffers(1, &m_swapchainFramebuffer);

        //vertex shader
        GLuint vertexShader_v2 = glCreateShader(GL_VERTEX_SHADER);
        glShaderSource(vertexShader_v2, 1, &s_vertexShader, nullptr);
        glCompileShader(vertexShader_v2);
        CheckShader(vertexShader_v2);

        GLuint fragmentShader_v2 = glCreateShader(GL_FRAGMENT_SHADER);
        glShaderSource(fragmentShader_v2, 1, &s_fragmentShader, nullptr);
        glCompileShader(fragmentShader_v2);
        CheckShader(fragmentShader_v2);

        m_program = glCreateProgram();
        glAttachShader(m_program, vertexShader_v2);
        glAttachShader(m_program, fragmentShader_v2);
        glLinkProgram(m_program);
        CheckProgram(m_program);
        glUseProgram(m_program);

        glDeleteShader(vertexShader_v2);
        glDeleteShader(fragmentShader_v2);

        GLuint apos = (GLuint) glGetAttribLocation(m_program, "aPosition");
        GLuint atex = (GLuint) glGetAttribLocation(m_program, "aTexCoord");
        m_videoTexLocation = glGetUniformLocation(m_program, "videoTex");
        m_texMatrixLocation = glGetUniformLocation(m_program, "uTexMatrix");
        m_fisheyeLocation = glGetUniformLocation(m_program, "uFisheye");
        m_colorModeLocation = glGetUniformLocation(m_program, "uColorMode");
        m_limitedLocation = glGetUniformLocation(m_program, "uLimited");
        m_exposureLocation = glGetUniformLocation(m_program, "uExposure");
        m_contrastLocation = glGetUniformLocation(m_program, "uContrast");
        m_gammaLocation = glGetUniformLocation(m_program, "uGamma");
        m_satLocation = glGetUniformLocation(m_program, "uSat");
        m_modelViewProjectionUniformLocation = glGetUniformLocation(m_program, "ModelViewProjection");      

        glGenVertexArrays(1, &m_vao);
        unsigned int VBO, EBO;
        glGenBuffers(1, &VBO);
        glGenBuffers(1, &EBO);
        glBindVertexArray(m_vao);

        glBindBuffer(GL_ARRAY_BUFFER, VBO);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, EBO);
        glEnableVertexAttribArray(apos);
        glEnableVertexAttribArray(atex);

        if (m_options->VideoMode == "190-FISHEYE") {
            m_pose = Translation({0.f, 0.f, 0.0f});
            m_scale = XrVector3f{1.0f, 1.0f, 1.0f};
            m_disdance = 0.0f;
            calculateFisheyeAttribute();
            glBufferData(GL_ARRAY_BUFFER, m_vertexCoordData.size() * sizeof(float), m_vertexCoordData.data(), GL_STATIC_DRAW);
            glBufferData(GL_ELEMENT_ARRAY_BUFFER, m_indices.size() * sizeof(GLuint), m_indices.data(), GL_STATIC_DRAW);
            glVertexAttribPointer(apos, 3, GL_FLOAT, GL_FALSE, 5 * sizeof(float), (void*)0);
            glVertexAttribPointer(atex, 2, GL_FLOAT, GL_FALSE, 5 * sizeof(float), (void*)(3 * sizeof(float)));
        } else if (m_options->VideoMode == "3D-SBS" || m_options->VideoMode == "3D-OU") {
            //set pose and scale when video mode is 3D-SBS or 3D-OU
            m_pose = Translation({0.f, 0.f, -3.0f});
            XrVector3f scale{1.8, 1.0, 1.0};
            m_scale = scale;
            if (m_options->VideoMode == "3D-SBS") {
                glBufferData(GL_ARRAY_BUFFER, sizeof(VERTICES_COORD), VERTICES_COORD, GL_STATIC_DRAW);
            } else if (m_options->VideoMode == "3D-OU") {
                glBufferData(GL_ARRAY_BUFFER, sizeof(VERTICES_COORD_OU), VERTICES_COORD_OU, GL_STATIC_DRAW);
            }
            glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(s_indices), s_indices, GL_STATIC_DRAW);
            glVertexAttribPointer(apos, 3, GL_FLOAT, GL_FALSE, 7 * sizeof(float), (void*)0);
            glVertexAttribPointer(atex, 2, GL_FLOAT, GL_FALSE, 7 * sizeof(float), (void*)(3 * sizeof(float)));
        } else if (m_options->VideoMode == "360") {
            //set pose and scale when video mode is 360
            m_pose = Translation({0.f, 0.f, 0.0f});
            XrVector3f scale{1.0, 1.0, 1.0};
            m_scale = scale;

            calculateAttribute();
            glBufferData(GL_ARRAY_BUFFER, m_vertexCoordData.size() * sizeof(float), m_vertexCoordData.data(), GL_STATIC_DRAW);
            glBufferData(GL_ELEMENT_ARRAY_BUFFER, m_indices.size() * sizeof(GLuint), m_indices.data(), GL_STATIC_DRAW);
            glVertexAttribPointer(apos, 3, GL_FLOAT, GL_FALSE, 5 * sizeof(float), (void*)0);
            glVertexAttribPointer(atex, 2, GL_FLOAT, GL_FALSE, 5 * sizeof(float), (void*)(3 * sizeof(float)));
        } else if (m_options->VideoMode == "2D") {
            m_pose = Translation({0.f, 0.f, -3.0f});
            XrVector3f scale{1.8, 1.0, 1.0};
            m_scale = scale;

            glBufferData(GL_ARRAY_BUFFER, sizeof(VERTICES_COORD_2D), VERTICES_COORD_2D, GL_STATIC_DRAW);
            glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(s_indices), s_indices, GL_STATIC_DRAW);
            glVertexAttribPointer(apos, 3, GL_FLOAT, GL_FALSE, 5 * sizeof(float), (void*)0);
            glVertexAttribPointer(atex, 2, GL_FLOAT, GL_FALSE, 5 * sizeof(float), (void*)(3 * sizeof(float)));
        }

        glUniform1i(m_videoTexLocation, 0);
        const float identity[16] = {
            1, 0, 0, 0,
            0, 1, 0, 0,
            0, 0, 1, 0,
            0, 0, 0, 1
        };
        memcpy(m_texMatrix[0], identity, sizeof(identity));
        memcpy(m_texMatrix[1], identity, sizeof(identity));
    }

    JNIEnv* GetJniEnv() {
        if (!m_options || !m_options->Vm) return nullptr;
        JNIEnv* env = nullptr;
        if (m_options->Vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
            if (m_options->Vm->AttachCurrentThread(&env, nullptr) != JNI_OK) {
                return nullptr;
            }
        }
        return env;
    }

    bool CreateVideoSurfaces(int width, int height) override {
        ksGpuContext_SetCurrent(&window.context);
        JNIEnv* env = GetJniEnv();
        if (!env) {
            Log::Write(Log::Level::Error, "CreateVideoSurfaces: no JNI env");
            return false;
        }

        glGenTextures(2, m_oesTex);
        GLfloat maxAniso = 1.0f;
        glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &maxAniso);
        const GLfloat aniso = maxAniso > 8.0f ? 8.0f : maxAniso;
        for (int i = 0; i < 2; i++) {
            glBindTexture(GL_TEXTURE_EXTERNAL_OES, m_oesTex[i]);
            glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            if (aniso > 1.0f) {
                glTexParameterf(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAX_ANISOTROPY_EXT, aniso);
            }
        }
        glBindTexture(GL_TEXTURE_EXTERNAL_OES, 0);

        jclass stCls = env->FindClass("android/graphics/SurfaceTexture");
        jclass sfCls = env->FindClass("android/view/Surface");
        if (!stCls || !sfCls) {
            Log::Write(Log::Level::Error, "CreateVideoSurfaces: class not found");
            return false;
        }
        jmethodID stCtor = env->GetMethodID(stCls, "<init>", "(I)V");
        jmethodID setSize = env->GetMethodID(stCls, "setDefaultBufferSize", "(II)V");
        jmethodID sfCtor = env->GetMethodID(sfCls, "<init>", "(Landroid/graphics/SurfaceTexture;)V");
        m_stUpdate = env->GetMethodID(stCls, "updateTexImage", "()V");
        m_stGetMatrix = env->GetMethodID(stCls, "getTransformMatrix", "([F)V");
        m_stGetTs = env->GetMethodID(stCls, "getTimestamp", "()J");
        if (!stCtor || !setSize || !sfCtor || !m_stUpdate || !m_stGetMatrix) {
            Log::Write(Log::Level::Error, "CreateVideoSurfaces: method not found");
            return false;
        }

        jfloatArray localArr = env->NewFloatArray(16);
        m_texMatrixArr = (jfloatArray)env->NewGlobalRef(localArr);
        env->DeleteLocalRef(localArr);

        for (int i = 0; i < 2; i++) {
            jobject st = env->NewObject(stCls, stCtor, (jint)m_oesTex[i]);
            env->CallVoidMethod(st, setSize, width, height);
            jobject sf = env->NewObject(sfCls, sfCtor, st);
            m_stObj[i] = env->NewGlobalRef(st);
            m_sfObj[i] = env->NewGlobalRef(sf);
            m_videoWin[i] = ANativeWindow_fromSurface(env, m_sfObj[i]);
            env->DeleteLocalRef(st);
            env->DeleteLocalRef(sf);
            Log::Write(Log::Level::Info, Fmt("video surface eye=%d tex=%u win=%p", i, m_oesTex[i], m_videoWin[i]));
        }
        m_videoReady = m_videoWin[0] && m_videoWin[1];
        m_sync.queued[0] = 0;
        m_sync.queued[1] = 0;
        m_sync.drain = false;
        m_sync.inStereoRender = false;
        return m_videoReady;
    }

    ANativeWindow* GetVideoWindow(int eye) override {
        if (eye < 0 || eye > 1) return nullptr;
        return m_videoWin[eye];
    }

    VideoSurfaceSync* GetVideoSync() override { return &m_sync; }

    void DrainSurfacesIfNeeded(JNIEnv* env) {
        (void)env;
        // Do not updateTexImage both OES textures here — Adreno can invalidate
        // the first eye. Per-eye update happens in RenderView.
        m_sync.drain = false;
    }

    void UpdateOneEyeTexture(int eye, JNIEnv* env) {
        if (eye < 0 || eye > 1 || !m_stObj[eye] || !m_stUpdate) return;
        glBindTexture(GL_TEXTURE_EXTERNAL_OES, m_oesTex[eye]);
        env->CallVoidMethod(m_stObj[eye], m_stUpdate);
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
            return;
        }
        env->CallVoidMethod(m_stObj[eye], m_stGetMatrix, m_texMatrixArr);
        env->GetFloatArrayRegion(m_texMatrixArr, 0, 16, m_texMatrix[eye]);
    }

    void UpdateVideoTextures() override {
        JNIEnv* env = GetJniEnv();
        if (env) DrainSurfacesIfNeeded(env);
        m_sync.inStereoRender = true;
    }

    void EndVideoFrame() override { m_sync.inStereoRender = false; }

    void ReleaseVideoSurfaces() {
        JNIEnv* env = GetJniEnv();
        for (int i = 0; i < 2; i++) {
            if (m_videoWin[i]) {
                ANativeWindow_release(m_videoWin[i]);
                m_videoWin[i] = nullptr;
            }
            if (env) {
                if (m_sfObj[i]) {
                    env->DeleteGlobalRef(m_sfObj[i]);
                    m_sfObj[i] = nullptr;
                }
                if (m_stObj[i]) {
                    env->DeleteGlobalRef(m_stObj[i]);
                    m_stObj[i] = nullptr;
                }
            }
        }
        if (env && m_texMatrixArr) {
            env->DeleteGlobalRef(m_texMatrixArr);
            m_texMatrixArr = nullptr;
        }
        if (m_oesTex[0] || m_oesTex[1]) {
            glDeleteTextures(2, m_oesTex);
            m_oesTex[0] = m_oesTex[1] = 0;
        }
        m_videoReady = false;
    }

    void CheckShader(GLuint shader) {
        GLint r = 0;
        glGetShaderiv(shader, GL_COMPILE_STATUS, &r);
        if (r == GL_FALSE) {
            GLchar msg[4096] = {};
            GLsizei length;
            glGetShaderInfoLog(shader, sizeof(msg), &length, msg);
            THROW(Fmt("Compile shader failed: %s", msg));
        }
    }

    void CheckProgram(GLuint prog) {
        GLint r = 0;
        glGetProgramiv(prog, GL_LINK_STATUS, &r);
        if (r == GL_FALSE) {
            GLchar msg[4096] = {};
            GLsizei length;
            glGetProgramInfoLog(prog, sizeof(msg), &length, msg);
            THROW(Fmt("Link program failed: %s", msg));
        }
    }

    int64_t SelectColorSwapchainFormat(const std::vector<int64_t>& runtimeFormats) const override {
        // List of supported color swapchain formats.
        constexpr int64_t SupportedColorSwapchainFormats[] = {
            GL_RGBA8,
            GL_RGBA8_SNORM,
        };

        auto swapchainFormatIt =
            std::find_first_of(runtimeFormats.begin(), runtimeFormats.end(), std::begin(SupportedColorSwapchainFormats),
                               std::end(SupportedColorSwapchainFormats));
        if (swapchainFormatIt == runtimeFormats.end()) {
            THROW("No runtime swapchain format supported for color swapchain");
        }

        return *swapchainFormatIt;
    }

    const XrBaseInStructure* GetGraphicsBinding() const override {
        return reinterpret_cast<const XrBaseInStructure*>(&m_graphicsBinding);
    }

    std::vector<XrSwapchainImageBaseHeader*> AllocateSwapchainImageStructs(
        uint32_t capacity, const XrSwapchainCreateInfo& /*swapchainCreateInfo*/) override {
        // Allocate and initialize the buffer of image structs (must be sequential in memory for xrEnumerateSwapchainImages).
        // Return back an array of pointers to each swapchain image struct so the consumer doesn't need to know the type/size.
        std::vector<XrSwapchainImageOpenGLESKHR> swapchainImageBuffer(capacity);
        std::vector<XrSwapchainImageBaseHeader*> swapchainImageBase;
        for (XrSwapchainImageOpenGLESKHR& image : swapchainImageBuffer) {
            image.type = XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR;
            swapchainImageBase.push_back(reinterpret_cast<XrSwapchainImageBaseHeader*>(&image));
        }

        // Keep the buffer alive by moving it into the list of buffers.
        m_swapchainImageBuffers.push_back(std::move(swapchainImageBuffer));

        return swapchainImageBase;
    }

    uint32_t GetDepthTexture(uint32_t colorTexture) {
        // If a depth-stencil view has already been created for this back-buffer, use it.
        auto depthBufferIt = m_colorToDepthMap.find(colorTexture);
        if (depthBufferIt != m_colorToDepthMap.end()) {
            return depthBufferIt->second;
        }

        // This back-buffer has no corresponding depth-stencil texture, so create one with matching dimensions.

        GLint width;
        GLint height;
        glBindTexture(GL_TEXTURE_2D, colorTexture);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);

        uint32_t depthTexture;
        glGenTextures(1, &depthTexture);
        glBindTexture(GL_TEXTURE_2D, depthTexture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, width, height, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, nullptr);

        m_colorToDepthMap.insert(std::make_pair(colorTexture, depthTexture));

        return depthTexture;
    }

    void RenderView(const XrCompositionLayerProjectionView& layerView, const XrSwapchainImageBaseHeader* swapchainImage,
                    int64_t swapchainFormat, const std::vector<Cube>& cubes) override {
    }

    void RenderView(const XrCompositionLayerProjectionView& layerView, const XrSwapchainImageBaseHeader* swapchainImage,
                    int64_t swapchainFormat, const std::shared_ptr<MediaFrame>& frame, const int32_t eye) override {
        CHECK(layerView.subImage.imageArrayIndex == 0);  // Texture arrays not supported.
        UNUSED_PARM(swapchainFormat);                    // Not used in this function for now.

        glBindFramebuffer(GL_FRAMEBUFFER, m_swapchainFramebuffer);

        const uint32_t colorTexture = reinterpret_cast<const XrSwapchainImageOpenGLESKHR*>(swapchainImage)->image;

        glViewport(static_cast<GLint>(layerView.subImage.imageRect.offset.x),
                   static_cast<GLint>(layerView.subImage.imageRect.offset.y),
                   static_cast<GLsizei>(layerView.subImage.imageRect.extent.width),
                   static_cast<GLsizei>(layerView.subImage.imageRect.extent.height));

        glDisable(GL_BLEND);
        glFrontFace(GL_CW);
        glCullFace(GL_BACK);
        if (m_options->VideoMode == "190-FISHEYE") {
            glDisable(GL_CULL_FACE);
        } else {
            glEnable(GL_CULL_FACE);
        }
        glEnable(GL_DEPTH_TEST);

        const uint32_t depthTexture = GetDepthTexture(colorTexture);

        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, colorTexture, 0);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depthTexture, 0);

        // Clear swapchain and depth buffer.
        glClearColor(DarkSlateGray[0], DarkSlateGray[1], DarkSlateGray[2], DarkSlateGray[3]);
        glClearDepthf(1.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);

        glUseProgram(m_program);
        glBindVertexArray(m_vao);

        const auto& pose = layerView.pose;
        XrMatrix4x4f proj;
        XrMatrix4x4f_CreateProjectionFov(&proj, GRAPHICS_OPENGL_ES, layerView.fov, 0.05f, 100.0f);
        XrMatrix4x4f toView;
        XrVector3f scale{1.f, 1.f, 1.f};
        XrMatrix4x4f_CreateTranslationRotationScale(&toView, &pose.position, &pose.orientation, &scale);
        XrMatrix4x4f view;
        XrMatrix4x4f_InvertRigidBody(&view, &toView);
        XrMatrix4x4f vp;
        XrMatrix4x4f_Multiply(&vp, &proj, &view);

        //modify screen position
        if (m_options->VideoMode != "190-FISHEYE" && m_options->VideoMode != "360") {
            m_pose.position.z = m_disdance;
        }

        XrMatrix4x4f model;
        XrMatrix4x4f mvp;
        XrMatrix4x4f_CreateTranslationRotationScale(&model, &m_pose.position, &m_pose.orientation, &m_scale);
        XrMatrix4x4f_Multiply(&mvp, &vp, &model);

        if (m_oesTex[0] != 0) {
            if (m_options->VideoMode == "3D-SBS" || m_options->VideoMode == "3D-OU") {
                GLuint aTexCoord = (GLuint) glGetAttribLocation(m_program, "aTexCoord");
                int32_t offset = 3 + (eye * 2);
                glVertexAttribPointer(aTexCoord, 2, GL_FLOAT, GL_FALSE, 7 * sizeof(float), (void*)(offset * sizeof(float)));
                glEnableVertexAttribArray(aTexCoord);
            }

            const int eyeIndex = (eye == 1 && m_oesTex[1] != 0) ? 1 : 0;
            if (m_videoReady) {
                JNIEnv* env = GetJniEnv();
                if (env) {
                    UpdateOneEyeTexture(eyeIndex, env);
                }
            }
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_EXTERNAL_OES, m_oesTex[eyeIndex]);
            glUniform1i(m_videoTexLocation, 0);
            glUniform1i(m_fisheyeLocation, m_options->VideoMode == "190-FISHEYE" ? 1 : 0);
            glUniform1i(m_colorModeLocation, m_colorMode);
            glUniform1i(m_limitedLocation, m_limitedExpand ? 1 : 0);
            glUniform1f(m_exposureLocation, m_exposure);
            glUniform1f(m_contrastLocation, m_contrast);
            glUniform1f(m_gammaLocation, m_gamma);
            glUniform1f(m_satLocation, m_saturation);
            glUniformMatrix4fv(m_texMatrixLocation, 1, GL_FALSE, m_texMatrix[eyeIndex]);
            glUniformMatrix4fv(m_modelViewProjectionUniformLocation, 1, GL_FALSE, reinterpret_cast<const GLfloat*>(&mvp));

            if (m_options->VideoMode == "3D-SBS" || m_options->VideoMode == "3D-OU" || m_options->VideoMode == "2D") {
                glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_INT, 0);
            } else if (m_options->VideoMode == "360" || m_options->VideoMode == "190-FISHEYE") {
                glDrawElements(GL_TRIANGLES, m_indices.size(), GL_UNSIGNED_INT, 0);
            }
        }

        if (m_showModePatch) {
            static const float kModeColor[][3] = {
                {1.f, 0.15f, 0.15f},
                {0.15f, 1.f, 0.2f},
                {0.2f, 0.4f, 1.f},
                {1.f, 0.9f, 0.15f},
                {1.f, 0.2f, 1.f},
                {1.f, 1.f, 1.f},
            };
            const int mode = std::max(0, std::min(m_colorMode, 5));
            const int bar = std::max(32, layerView.subImage.imageRect.extent.width / 28);
            glEnable(GL_SCISSOR_TEST);
            glScissor(layerView.subImage.imageRect.offset.x, layerView.subImage.imageRect.offset.y, bar, bar);
            glClearColor(kModeColor[mode][0], kModeColor[mode][1], kModeColor[mode][2], 1.f);
            glClear(GL_COLOR_BUFFER_BIT);
            glDisable(GL_SCISSOR_TEST);
        }

        DrawPlaybackHud(layerView);

        glBindVertexArray(0);
        glUseProgram(0);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }

    void FillScreenRect(const XrCompositionLayerProjectionView& layerView, float ndcL, float ndcR, float ndcB, float ndcT,
                        float r, float g, float b) {
        const int ox = layerView.subImage.imageRect.offset.x;
        const int oy = layerView.subImage.imageRect.offset.y;
        const int w = layerView.subImage.imageRect.extent.width;
        const int h = layerView.subImage.imageRect.extent.height;
        auto toPx = [&](float ndcX, float ndcY, int& px, int& py) {
            px = ox + (int)std::lround((ndcX * 0.5f + 0.5f) * (float)w);
            py = oy + (int)std::lround((ndcY * 0.5f + 0.5f) * (float)h);
        };
        int x0, y0, x1, y1;
        toPx(ndcL, ndcB, x0, y0);
        toPx(ndcR, ndcT, x1, y1);
        if (x1 < x0) std::swap(x0, x1);
        if (y1 < y0) std::swap(y0, y1);
        x0 = std::max(ox, x0);
        y0 = std::max(oy, y0);
        x1 = std::min(ox + w, x1);
        y1 = std::min(oy + h, y1);
        if (x1 <= x0 || y1 <= y0) return;
        glEnable(GL_SCISSOR_TEST);
        glScissor(x0, y0, x1 - x0, y1 - y0);
        glClearColor(r, g, b, 1.f);
        glClear(GL_COLOR_BUFFER_BIT);
        glDisable(GL_SCISSOR_TEST);
    }

    void ShowPlaybackHud(float seconds = kHudShowSeconds) {
        m_hudVisibleUntil = std::chrono::steady_clock::now() +
                            std::chrono::milliseconds((int)(seconds * 1000.f));
    }

    bool IsPlaybackHudVisible() const {
        if (m_triggerHeld) return true;
        return std::chrono::steady_clock::now() < m_hudVisibleUntil;
    }

    void DrawPlaybackHud(const XrCompositionLayerProjectionView& layerView) {
        if (!m_player || !IsPlaybackHudVisible()) return;
        const int64_t dur = m_player->getDurationUs();
        const int64_t pos = m_player->getPositionUs();
        float progress = 0.f;
        if (dur > 0) {
            progress = std::max(0.f, std::min(1.f, (float)((double)pos / (double)dur)));
        }
        const float vol = std::max(0.f, std::min(1.f, m_player->getVolume()));

        // Progress track + fill
        FillScreenRect(layerView, kHudProgressL, kHudProgressR, kHudProgressB, kHudProgressT, 0.08f, 0.08f, 0.1f);
        const float fillR = kHudProgressL + (kHudProgressR - kHudProgressL) * progress;
        if (fillR > kHudProgressL + 0.002f) {
            FillScreenRect(layerView, kHudProgressL, fillR, kHudProgressB, kHudProgressT, 0.85f, 0.85f, 0.9f);
        }
        // Hover / aim highlight on progress
        if (m_hudHoverProgress) {
            const float cx = kHudProgressL + (kHudProgressR - kHudProgressL) * m_hudHoverT;
            FillScreenRect(layerView, cx - 0.008f, cx + 0.008f, kHudProgressB - 0.01f, kHudProgressT + 0.01f, 1.f, 0.55f,
                           0.2f);
        }

        // Volume track + fill (bottom → top)
        FillScreenRect(layerView, kHudVolumeL, kHudVolumeR, kHudVolumeB, kHudVolumeT, 0.08f, 0.08f, 0.1f);
        const float volT = kHudVolumeB + (kHudVolumeT - kHudVolumeB) * vol;
        if (volT > kHudVolumeB + 0.002f) {
            FillScreenRect(layerView, kHudVolumeL, kHudVolumeR, kHudVolumeB, volT, 0.35f, 0.75f, 1.f);
        }
        if (m_hudHoverVolume) {
            const float cy = kHudVolumeB + (kHudVolumeT - kHudVolumeB) * m_hudHoverT;
            FillScreenRect(layerView, kHudVolumeL - 0.01f, kHudVolumeR + 0.01f, cy - 0.01f, cy + 0.01f, 1.f, 0.55f, 0.2f);
        }
    }

    //------------------------------------------------------------------
    #define PI 3.1415926535
    #define RADIAN(x) ((x) * PI / 180)
    void calculateAttribute() {
        m_vertexCount = 0;
        float angle_span = 1;
        int32_t index_width = 0;
        for (float vAngle = 0; vAngle <= 180; vAngle += angle_span) {      //vertical
            for (float hAngle = 0; hAngle <= 360; hAngle += angle_span) {
                float x = (float) m_radius * sin(RADIAN(vAngle)) * sin(RADIAN(hAngle));
                float y = (float) m_radius * cos(RADIAN(vAngle));
                float z = (float) m_radius * sin(RADIAN(vAngle)) * cos(RADIAN(hAngle));

                m_vertexCoordData.push_back(x);
                m_vertexCoordData.push_back(y);
                m_vertexCoordData.push_back(z);

                float textureCoords_x = 1 - hAngle / 360;
                float textureCoords_y = 1 - vAngle / 180;
                m_vertexCoordData.push_back(textureCoords_x);
                m_vertexCoordData.push_back(textureCoords_y);

                if (vAngle == angle_span && hAngle == 0) {
                    index_width = m_vertexCount;
                }
                if (vAngle > 0 && hAngle > 0) {
                    m_indices.push_back(m_vertexCount);
                    m_indices.push_back(m_vertexCount - index_width);
                    m_indices.push_back(m_vertexCount - index_width - 1);
                    m_indices.push_back(m_vertexCount);
                    m_indices.push_back(m_vertexCount - index_width - 1);
                    m_indices.push_back(m_vertexCount - 1);
                }
                m_vertexCount++;
            }
        }
        Log::Write(Log::Level::Error, Fmt("m_point:%d, m_vertexCount:%d, m_indicesCount:%d ", m_vertexCoordData.size(), m_vertexCount, m_indices.size()));
    }

    void calculateFisheyeAttribute() {
        m_vertexCoordData.clear();
        m_indices.clear();
        m_vertexCount = 0;
        const float fov = 190.0f;
        const float halfFov = fov * 0.5f;
        const float angle_span = 1.0f;
        const float radius = 12.0f;
        m_radius = radius;

        const int rings = (int)(halfFov / angle_span) + 1;
        const int segs = (int)(360.0f / angle_span) + 1;
        for (int i = 0; i < rings; i++) {
            float thetaDeg = i * angle_span;
            if (thetaDeg > halfFov) thetaDeg = halfFov;
            float theta = RADIAN(thetaDeg);
            for (int j = 0; j < segs; j++) {
                float phi = RADIAN(j * angle_span);
                float x = radius * sin(theta) * cos(phi);
                float y = radius * sin(theta) * sin(phi);
                float z = -radius * cos(theta);

                float r = thetaDeg / halfFov;
                float u = 0.5f + 0.5f * r * (float)cos(phi);
                float v = 0.5f + 0.5f * r * (float)sin(phi);

                m_vertexCoordData.push_back(x);
                m_vertexCoordData.push_back(y);
                m_vertexCoordData.push_back(z);
                m_vertexCoordData.push_back(u);
                m_vertexCoordData.push_back(v);
                m_vertexCount++;
            }
        }
        for (int i = 1; i < rings; i++) {
            for (int j = 1; j < segs; j++) {
                GLuint i0 = (GLuint)((i - 1) * segs + (j - 1));
                GLuint i1 = (GLuint)((i - 1) * segs + j);
                GLuint i2 = (GLuint)(i * segs + (j - 1));
                GLuint i3 = (GLuint)(i * segs + j);
                m_indices.push_back(i0);
                m_indices.push_back(i2);
                m_indices.push_back(i1);
                m_indices.push_back(i1);
                m_indices.push_back(i2);
                m_indices.push_back(i3);
            }
        }
        Log::Write(Log::Level::Info, Fmt("fisheye mesh verts=%d idx=%d", m_vertexCount, (int)m_indices.size()));
    }

    bool ProjectAimToHud(const XrPosef& viewPose, const XrFovf& fov, const XrPosef& aimPose, float& outX, float& outY) {
        const XrVector3f aimFwd = QuatRotate(aimPose.orientation, XrVector3f{0.f, 0.f, -1.f});
        const XrVector3f toAim = VecSub(aimPose.position, viewPose.position);
        // Prefer aim ray from controller through a plane ~1.5m ahead in view forward.
        const XrVector3f viewFwd = QuatRotate(viewPose.orientation, XrVector3f{0.f, 0.f, -1.f});
        const float planeDist = 1.5f;
        const float denom = aimFwd.x * viewFwd.x + aimFwd.y * viewFwd.y + aimFwd.z * viewFwd.z;
        XrVector3f hitWorld;
        if (fabsf(denom) > 1e-4f) {
            // Plane through (viewPos + viewFwd * planeDist), normal = viewFwd
            const XrVector3f planePoint{viewPose.position.x + viewFwd.x * planeDist,
                                        viewPose.position.y + viewFwd.y * planeDist,
                                        viewPose.position.z + viewFwd.z * planeDist};
            const XrVector3f w = VecSub(planePoint, aimPose.position);
            const float t = (w.x * viewFwd.x + w.y * viewFwd.y + w.z * viewFwd.z) / denom;
            if (t <= 0.05f) return false;
            hitWorld = XrVector3f{aimPose.position.x + aimFwd.x * t, aimPose.position.y + aimFwd.y * t,
                                  aimPose.position.z + aimFwd.z * t};
        } else {
            (void)toAim;
            return false;
        }

        const XrVector3f local = QuatRotate(QuatConjugate(viewPose.orientation), VecSub(hitWorld, viewPose.position));
        if (local.z > -0.05f) return false;
        const float nx = -local.x / local.z;
        const float ny = -local.y / local.z;
        const float tanL = tanf(fabsf(fov.angleLeft));
        const float tanR = tanf(fabsf(fov.angleRight));
        const float tanD = tanf(fabsf(fov.angleDown));
        const float tanU = tanf(fabsf(fov.angleUp));
        // Map to [-1,1] where -1 = left/down edge of fov
        outX = (nx + tanL) / (tanL + tanR) * 2.f - 1.f;
        outY = (ny + tanD) / (tanD + tanU) * 2.f - 1.f;
        return true;
    }

    void SetPlayer(CPlayer* player) override { m_player = player; }

    void UpdateHudInteraction(const XrPosef& viewPose, const XrFovf& fov, const XrPosef* aimPose, const bool* aimValid,
                              int aimCount) override {
        m_hudHoverProgress = false;
        m_hudHoverVolume = false;
        m_triggerHeld = m_triggerHeldThisFrame;
        m_triggerHeldThisFrame = false;

        if (!m_player || !aimPose || !aimValid || aimCount <= 0) return;
        if (!IsPlaybackHudVisible()) {
            m_triggerPressedPending = false;
            return;
        }

        bool pressed = m_triggerPressedPending;
        m_triggerPressedPending = false;

        for (int i = 0; i < aimCount; i++) {
            if (!aimValid[i]) continue;
            float hx = 0.f, hy = 0.f;
            if (!ProjectAimToHud(viewPose, fov, aimPose[i], hx, hy)) continue;

            if (hx >= kHudProgressL && hx <= kHudProgressR && hy >= kHudProgressB && hy <= kHudProgressT) {
                const float t = (hx - kHudProgressL) / (kHudProgressR - kHudProgressL);
                m_hudHoverProgress = true;
                m_hudHoverT = std::max(0.f, std::min(1.f, t));
                if (pressed) {
                    const int64_t dur = m_player->getDurationUs();
                    if (dur > 0) {
                        m_player->seekToUs((int64_t)((double)dur * (double)m_hudHoverT));
                    }
                    ShowPlaybackHud();
                    pressed = false;
                }
            } else if (hx >= kHudVolumeL && hx <= kHudVolumeR && hy >= kHudVolumeB && hy <= kHudVolumeT) {
                const float t = (hy - kHudVolumeB) / (kHudVolumeT - kHudVolumeB);
                m_hudHoverVolume = true;
                m_hudHoverT = std::max(0.f, std::min(1.f, t));
                if (pressed) {
                    m_player->setVolume(m_hudHoverT);
                    ShowPlaybackHud();
                    pressed = false;
                }
            }
        }
    }

    void LogColorState() {
        static const char* kNames[] = {"raw", "dlogm-linear", "dlogm-rec709", "dlogm-rec1886", "cinema-rec709", "limited-only"};
        const int mode = std::max(0, std::min(m_colorMode, 5));
        Log::Write(Log::Level::Error,
                   Fmt("color mode=%d %s limited=%d exp=%.3f con=%.3f gamma=%.3f sat=%.3f", mode, kNames[mode],
                       m_limitedExpand ? 1 : 0, m_exposure, m_contrast, m_gamma, m_saturation));
    }

    void SetInputAction(int hand /*0-left, 1-right*/, controllerInputAction &input) override {
        const float dx = input.x - m_lastInput[hand].x;
        const float dy = input.y - m_lastInput[hand].y;
        
        if (m_player) {
            const float kDeadzone = 0.5f;
            if (hand == 0 && input.x < -kDeadzone && m_lastInput[hand].x >= -kDeadzone) {
                if (m_stickSeekArmed[hand]) {
                    m_player->seekRelativeUs(-kSeekStepUs);
                    ShowPlaybackHud();
                    m_stickSeekArmed[hand] = false;
                }
            } else if (hand == 1 && input.x > kDeadzone && m_lastInput[hand].x <= kDeadzone) {
                if (m_stickSeekArmed[hand]) {
                    m_player->seekRelativeUs(kSeekStepUs);
                    ShowPlaybackHud();
                    m_stickSeekArmed[hand] = false;
                }
            }
            if (fabsf(input.x) < 0.2f) {
                m_stickSeekArmed[hand] = true;
            }

            const bool hudWasVisible = IsPlaybackHudVisible();
            if (input.triggerValue > 0.55f) {
                m_triggerHeldThisFrame = true;
                ShowPlaybackHud(0.4f);
            }
            if (input.triggerPressed) {
                ShowPlaybackHud();
                if (hudWasVisible) {
                    m_triggerPressedPending = true;
                }
            }
        }

        m_lastInput[hand] = input;

        if (input.aPressed) {
            m_colorMode = (m_colorMode + 1) % 6;
            LogColorState();
        }
        if (input.bPressed) {
            m_exposure = 1.0f;
            m_contrast = 1.15f;
            m_gamma = 1.0f;
            m_saturation = 1.08f;
            Log::Write(Log::Level::Error, "color knobs reset");
            LogColorState();
        }
        if (input.xPressed) {
            m_limitedExpand = !m_limitedExpand;
            LogColorState();
        }
        if (input.yPressed) {
            m_showModePatch = !m_showModePatch;
            Log::Write(Log::Level::Error, Fmt("color patch %s", m_showModePatch ? "on" : "off"));
        }

        auto dead = [](float v) {
            const float dz = 0.18f;
            return (fabsf(v) < dz) ? 0.f : v;
        };
        const float sx = dead(input.x);
        const float sy = dead(input.y);
        if (input.hand == 1) {
            m_exposure = std::max(0.2f, std::min(3.0f, m_exposure + sy * 0.006f));
            m_contrast = std::max(0.4f, std::min(2.5f, m_contrast + sx * 0.006f));
        } else if (m_options->VideoMode == "190-FISHEYE" || m_options->VideoMode == "360") {
            m_gamma = std::max(0.4f, std::min(2.2f, m_gamma + sy * -0.004f));
            m_saturation = std::max(0.5f, std::min(2.0f, m_saturation + sx * 0.006f));
        } else {
            m_disdance += input.y * (-0.01f);
            if (m_disdance > -0.1f) {
                m_disdance = -0.1f;
            }
            float ratio = m_scale.x / m_scale.y;
            m_scale.x += input.x * 0.01f * ratio;
            m_scale.y += input.x * 0.01f;
        }
    };

   private:
#ifdef XR_USE_PLATFORM_ANDROID
    XrGraphicsBindingOpenGLESAndroidKHR m_graphicsBinding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR};
#endif

    std::list<std::vector<XrSwapchainImageOpenGLESKHR>> m_swapchainImageBuffers;
    CPlayer* m_player{nullptr};
    bool m_triggerPressedPending{false};
    bool m_triggerHeld{false};
    bool m_triggerHeldThisFrame{false};
    bool m_stickSeekArmed[2]{true, true};
    bool m_hudHoverProgress{false};
    bool m_hudHoverVolume{false};
    float m_hudHoverT{0.f};
    std::chrono::steady_clock::time_point m_hudVisibleUntil{};
    controllerInputAction m_lastInput[2];

    GLuint m_swapchainFramebuffer{0};
    GLuint m_program{0};
    GLint m_modelViewProjectionUniformLocation{0};
    GLint m_videoTexLocation{0};
    GLint m_texMatrixLocation{0};
    GLint m_fisheyeLocation{0};
    GLint m_colorModeLocation{0};
    GLint m_limitedLocation{0};
    GLint m_exposureLocation{0};
    GLint m_contrastLocation{0};
    GLint m_gammaLocation{0};
    GLint m_satLocation{0};
    GLuint m_vao{0};

    int m_colorMode{1};
    bool m_limitedExpand{false};
    bool m_showModePatch{true};
    float m_exposure{1.0f};
    float m_contrast{1.15f};
    float m_gamma{1.0f};
    float m_saturation{1.08f};

    // Map color buffer to associated depth buffer. This map is populated on demand.
    std::map<uint32_t, uint32_t> m_colorToDepthMap;
    std::shared_ptr<Options> m_options;
    float m_radius = 50;
    uint32_t m_vertexCount{};
    std::vector<float> m_vertexCoordData;
    std::vector<GLuint> m_indices;

    GLuint m_oesTex[2]{0, 0};
    jobject m_stObj[2]{nullptr, nullptr};
    jobject m_sfObj[2]{nullptr, nullptr};
    ANativeWindow* m_videoWin[2]{nullptr, nullptr};
    jmethodID m_stUpdate{nullptr};
    jmethodID m_stGetMatrix{nullptr};
    jmethodID m_stGetTs{nullptr};
    jfloatArray m_texMatrixArr{nullptr};
    float m_texMatrix[2][16]{};
    bool m_videoReady{false};
    VideoSurfaceSync m_sync;

    XrPosef m_pose = Translation({0.f, 0.f, -3.0f});
    XrVector3f m_scale{1.8, 1.0, 1.0};
    float m_disdance = -3.0f;
};
}  // namespace

std::shared_ptr<IGraphicsPlugin> CreateGraphicsPlugin_OpenGLES(const std::shared_ptr<Options>& options, std::shared_ptr<IPlatformPlugin> platformPlugin) {
    return std::make_shared<OpenGLESGraphicsPlugin>(options, platformPlugin);
}

#endif
