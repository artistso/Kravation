cmake_minimum_required(VERSION 3.22.1)
project("artengine_native" LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Vulkan REQUIRED)

add_library(artengine_native SHARED
    core/vulkan_context.cpp
    core/vulkan_stroke_compositor.cpp
    interop/ahb_interop.cpp
    gles/gles_stroke_renderer.cpp
    jni_bridge.cpp
)

target_include_directories(artengine_native PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(artengine_native PRIVATE
    android          # AHardwareBuffer & AAssetManager APIs
    EGL              # EGLImageKHR & EGL_ANDROID_native_fence_sync interop
    GLESv3           # OpenGL ES 3.2 front-buffer rendering
    Vulkan::Vulkan   # Vulkan 1.1+ tile & stroke compositing engine
    log
)
