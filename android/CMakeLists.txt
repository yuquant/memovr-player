cmake_minimum_required(VERSION 3.18.1)
project(osv_vr_player)

set(APP_GLUE_DIR ${ANDROID_NDK}/sources/android/native_app_glue)
include_directories(${APP_GLUE_DIR})
add_library(app-glue STATIC ${APP_GLUE_DIR}/android_native_app_glue.c)
target_compile_options(app-glue PRIVATE -O2)

add_definitions(-DXR_USE_PLATFORM_ANDROID)
add_definitions(-DXR_USE_GRAPHICS_API_OPENGL_ES)
set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -u ANativeActivity_onCreate")

file(GLOB LOCAL_HEADERS "app/*.h")
file(GLOB LOCAL_SOURCE "app/*.cpp")
list(FILTER LOCAL_SOURCE EXCLUDE REGEX ".*graphicsplugin_d3d.*")
list(FILTER LOCAL_SOURCE EXCLUDE REGEX ".*graphicsplugin_opengl\\.cpp")
list(FILTER LOCAL_SOURCE EXCLUDE REGEX ".*graphicsplugin_vulkan.*")
list(FILTER LOCAL_SOURCE EXCLUDE REGEX ".*d3d_common.*")
list(FILTER LOCAL_SOURCE EXCLUDE REGEX ".*platformplugin_win32.*")
list(FILTER LOCAL_SOURCE EXCLUDE REGEX ".*platformplugin_xlib.*")

LINK_DIRECTORIES(openxr_loader/${ANDROID_ABI})
include_directories(openxr_loader/include)
LINK_DIRECTORIES(build/Oboe/prefab/modules/oboe/libs/android.${ANDROID_ABI})
include_directories(build/Oboe/prefab/modules/oboe/include)

add_library(
        player
        SHARED
        ${LOCAL_SOURCE}
        ${LOCAL_HEADERS}
        openxr_loader/include/common/gfxwrapper_opengl.c
)

set_target_properties(player PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED YES
        CXX_EXTENSIONS NO)
target_compile_options(player PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:-O2 -fexceptions -frtti>
        $<$<COMPILE_LANGUAGE:C>:-O2>)

target_link_libraries(
        player
        oboe
        openxr_loader
        android
        mediandk
        EGL
        GLESv3
        app-glue
        log
)
