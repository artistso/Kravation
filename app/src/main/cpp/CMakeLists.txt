cmake_minimum_required(VERSION 3.22.1)
project("artengine_native" LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Vulkan REQUIRED)

add_library(artengine_native SHARED
    animation/cel_edit_session.cpp
    animation/cel_vulkan_upload.cpp
    animation/cel_vulkan_batch.cpp
    animation/cel_vulkan_sink.cpp
    animation/cel_vulkan_publication.cpp
    animation/cel_vulkan_readback.cpp
    animation/cel_vulkan_readback_batch.cpp
    animation/cel_vulkan_stage.cpp
    animation/cel_vulkan_stroke.cpp
    animation/cel_vulkan_blank.cpp
    animation/cel_vulkan_composite.cpp
    core/vulkan_context.cpp
    core/vulkan_stroke_compositor.cpp
    interop/ahb_interop.cpp
    gles/gles_stroke_renderer.cpp
    layers/vulkan_tile_pool.cpp
    layers/stroke_commit_commands.cpp
    layers/fallback_composite_commands.cpp
    layers/composite_tile_copy.cpp
    layers/layer_document.cpp
    layers/layer_effects.cpp
    storage/document_serializer.cpp
    third_party/lz4/lz4.c
    third_party/miniz/miniz.c
    third_party/miniz/miniz_tdef.c
    third_party/miniz/miniz_tinfl.c
    third_party/miniz/miniz_zip.c
    jni_bridge.cpp
)

target_include_directories(artengine_native PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/lz4
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/miniz
)

target_link_libraries(artengine_native PRIVATE
    android          # AHardwareBuffer & AAssetManager APIs
    EGL              # EGLImageKHR & EGL_ANDROID_native_fence_sync interop
    GLESv3           # OpenGL ES 3.2 front-buffer rendering
    Vulkan::Vulkan   # Vulkan 1.1+ tile & stroke compositing engine
    log
)
