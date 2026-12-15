#pragma once

#include <android/hardware_buffer.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl32.h>
#include <GLES2/gl2ext.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_android.h>
#include <cstdint>

class VulkanContext;

struct SharedStrokeSurface {
    AHardwareBuffer* ahb = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;

    // OpenGL ES side (for GLFrontBufferedRenderer & multi-buffered canvas display)
    EGLImageKHR eglImage = EGL_NO_IMAGE_KHR;
    EGLDisplay ownerEglDisplay = EGL_NO_DISPLAY;
    EGLContext ownerEglContext = EGL_NO_CONTEXT;
    GLuint glTexture = 0;
    GLuint glFbo = 0;

    // Vulkan side (for zero-copy stroke compositing & tile engine)
    VkImage vkImage = VK_NULL_HANDLE;
    VkDeviceMemory vkMemory = VK_NULL_HANDLE;
    VkImageView vkImageView = VK_NULL_HANDLE;
    bool vkInitializedLayout = false;

    bool create(uint32_t w, uint32_t h, const VulkanContext& vkCtx);
    void destroyGl();
    void destroy(VkDevice vkDevice);
};
