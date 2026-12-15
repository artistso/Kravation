#include "interop/ahb_interop.h"
#include "interop/egl_object_ownership.h"
#include "core/vulkan_context.h"

#include "diag/diag_android.h"

#define LOGI(...) KLOG_I("ArtEngineInterop", __VA_ARGS__)
#define LOGE(...) KLOG_E("ArtEngineInterop", __VA_ARGS__)

bool SharedStrokeSurface::create(uint32_t w, uint32_t h, const VulkanContext& vkCtx) {
    if (w == 0 || h == 0 || vkCtx.device == VK_NULL_HANDLE) {
        return false;
    }

    const EGLDisplay dpy = eglGetCurrentDisplay();
    const EGLContext context = eglGetCurrentContext();
    if (dpy == EGL_NO_DISPLAY || context == EGL_NO_CONTEXT) {
        LOGE("SharedStrokeSurface::create called without a current EGL display/context");
        return false;
    }

    destroy(vkCtx.device);
    ownerEglDisplay = dpy;
    ownerEglContext = context;

    width = w;
    height = h;
    vkInitializedLayout = false;

    // 1. Allocate AHardwareBuffer usable simultaneously by GLES and Vulkan (16-bit HDR RGBA16F)
    AHardwareBuffer_Desc desc = {};
    desc.width = width;
    desc.height = height;
    desc.layers = 1;
    desc.format = AHARDWAREBUFFER_FORMAT_R16G16B16A16_FLOAT;
    desc.usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
                 AHARDWAREBUFFER_USAGE_GPU_FRAMEBUFFER;

    if (AHardwareBuffer_allocate(&desc, &ahb) != 0 || !ahb) {
        LOGE("Failed to allocate RGBA16F AHardwareBuffer (%ux%u)", width, height);
        return false;
    }

    // 2. Bind AHardwareBuffer -> EGLImage -> GLES Texture & FBO (requires current EGLContext)
    auto pfnGetNativeClientBuffer = reinterpret_cast<PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC>(
        eglGetProcAddress("eglGetNativeClientBufferANDROID"));
    auto pfnCreateImageKHR = reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(
        eglGetProcAddress("eglCreateImageKHR"));
    auto pfnImageTargetTex2D = reinterpret_cast<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC>(
        eglGetProcAddress("glEGLImageTargetTexture2DOES"));

    if (!pfnGetNativeClientBuffer || !pfnCreateImageKHR || !pfnImageTargetTex2D) {
        LOGE("Missing EGL_ANDROID_get_native_client_buffer / OES_EGL_image proc addresses");
        destroy(vkCtx.device);
        return false;
    }

    EGLClientBuffer clientBuffer = pfnGetNativeClientBuffer(ahb);
    EGLint eglImgAttrs[] = { EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE };
    eglImage = pfnCreateImageKHR(
        dpy,
        EGL_NO_CONTEXT,
        EGL_NATIVE_BUFFER_ANDROID,
        clientBuffer,
        eglImgAttrs
    );
    if (eglImage == EGL_NO_IMAGE_KHR) {
        LOGE("eglCreateImageKHR failed for AHardwareBuffer");
        destroy(vkCtx.device);
        return false;
    }

    GLint prevTex = 0;
    GLint prevFbo = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex);
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);

    glGenTextures(1, &glTexture);
    glBindTexture(GL_TEXTURE_2D, glTexture);
    pfnImageTargetTex2D(GL_TEXTURE_2D, static_cast<GLeglImageOES>(eglImage));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    glGenFramebuffers(1, &glFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, glFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, glTexture, 0);
    GLenum fboStatus = glCheckFramebufferStatus(GL_FRAMEBUFFER);

    // Clear initial FBO contents to transparent premultiplied RGBA16F
    if (fboStatus == GL_FRAMEBUFFER_COMPLETE) {
        glViewport(0, 0, static_cast<GLsizei>(width), static_cast<GLsizei>(height));
        glDisable(GL_SCISSOR_TEST);
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        glClear(GL_COLOR_BUFFER_BIT);
    }

    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prevTex));
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));

    if (fboStatus != GL_FRAMEBUFFER_COMPLETE) {
        LOGE("SharedStrokeSurface GLES FBO incomplete: 0x%x", fboStatus);
        destroy(vkCtx.device);
        return false;
    }

    // 3. Import the exact same AHardwareBuffer into Vulkan VkImage + VkDeviceMemory + VkImageView
    VkAndroidHardwareBufferFormatPropertiesANDROID formatProps = {
        .sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_FORMAT_PROPERTIES_ANDROID,
    };
    VkAndroidHardwareBufferPropertiesANDROID ahbProps = {
        .sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID,
        .pNext = &formatProps,
    };

    if (vkCtx.pfnGetAhbPropertiesANDROID(vkCtx.device, ahb, &ahbProps) != VK_SUCCESS) {
        LOGE("vkGetAndroidHardwareBufferPropertiesANDROID failed");
        destroy(vkCtx.device);
        return false;
    }

    VkExternalMemoryImageCreateInfo extMemImageInfo = {
        .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
        .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID,
    };

    VkFormat vkFormat = (formatProps.format != VK_FORMAT_UNDEFINED)
        ? formatProps.format
        : VK_FORMAT_R16G16B16A16_SFLOAT;

    VkImageCreateInfo imageInfo = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .pNext = &extMemImageInfo,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = vkFormat,
        .extent = { width, height, 1 },
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_SAMPLED_BIT |
                 VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                 VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                 VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };

    if (vkCreateImage(vkCtx.device, &imageInfo, nullptr, &vkImage) != VK_SUCCESS) {
        LOGE("vkCreateImage failed for imported AHardwareBuffer");
        destroy(vkCtx.device);
        return false;
    }

    VkImportAndroidHardwareBufferInfoANDROID importInfo = {
        .sType = VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID,
        .buffer = ahb,
    };
    VkMemoryDedicatedAllocateInfo dedicatedInfo = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
        .pNext = &importInfo,
        .image = vkImage,
    };

    uint32_t memTypeIndex = vkCtx.findMemoryType(
        ahbProps.memoryTypeBits,
        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT
    );

    VkMemoryAllocateInfo allocInfo = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .pNext = &dedicatedInfo,
        .allocationSize = ahbProps.allocationSize,
        .memoryTypeIndex = memTypeIndex,
    };

    if (vkAllocateMemory(vkCtx.device, &allocInfo, nullptr, &vkMemory) != VK_SUCCESS) {
        LOGE("vkAllocateMemory failed for imported AHardwareBuffer");
        destroy(vkCtx.device);
        return false;
    }

    if (vkBindImageMemory(vkCtx.device, vkImage, vkMemory, 0) != VK_SUCCESS) {
        LOGE("vkBindImageMemory failed for imported AHardwareBuffer");
        destroy(vkCtx.device);
        return false;
    }

    VkImageViewCreateInfo viewInfo = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = vkImage,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = vkFormat,
        .subresourceRange = {
            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
            .baseMipLevel = 0,
            .levelCount = 1,
            .baseArrayLayer = 0,
            .layerCount = 1,
        },
    };

    if (vkCreateImageView(vkCtx.device, &viewInfo, nullptr, &vkImageView) != VK_SUCCESS) {
        LOGE("vkCreateImageView failed for imported AHardwareBuffer");
        destroy(vkCtx.device);
        return false;
    }

    LOGI("SharedStrokeSurface created (%ux%u RGBA16F zero-copy AHB)", width, height);
    return true;
}

void SharedStrokeSurface::destroyGl() {
    const EGLContext currentContext = eglGetCurrentContext();
    const EGLDisplay currentDisplay = eglGetCurrentDisplay();
    if (ownsCurrentGlContext(ownerEglContext, ownerEglDisplay, currentContext,
                             currentDisplay, EGL_NO_CONTEXT, EGL_NO_DISPLAY)) {
        if (glFbo != 0) glDeleteFramebuffers(1, &glFbo);
        if (glTexture != 0) glDeleteTextures(1, &glTexture);
    } else if (glFbo != 0 || glTexture != 0) {
        // These names belong to another context. Deleting them here can delete
        // unrelated objects in the current context. They may survive until the
        // original context/share group is destroyed.
        LOGE("SharedStrokeSurface GL names abandoned outside owning context");
    }
    glFbo = 0;
    glTexture = 0;

    if (eglImage != EGL_NO_IMAGE_KHR) {
        if (ownsCurrentEglDisplay(ownerEglDisplay, currentDisplay, EGL_NO_DISPLAY)) {
            auto pfnDestroyImageKHR = reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(
                eglGetProcAddress("eglDestroyImageKHR"));
            if (!pfnDestroyImageKHR || !pfnDestroyImageKHR(ownerEglDisplay, eglImage)) {
                LOGE("SharedStrokeSurface EGLImage destruction failed");
            }
        } else {
            LOGE("SharedStrokeSurface EGLImage abandoned outside owning display");
        }
        eglImage = EGL_NO_IMAGE_KHR;
    }
    ownerEglContext = EGL_NO_CONTEXT;
    ownerEglDisplay = EGL_NO_DISPLAY;
}

void SharedStrokeSurface::destroy(VkDevice vkDevice) {
    destroyGl();

    if (vkDevice != VK_NULL_HANDLE) {
        if (vkImageView != VK_NULL_HANDLE) {
            vkDestroyImageView(vkDevice, vkImageView, nullptr);
            vkImageView = VK_NULL_HANDLE;
        }
        if (vkImage != VK_NULL_HANDLE) {
            vkDestroyImage(vkDevice, vkImage, nullptr);
            vkImage = VK_NULL_HANDLE;
        }
        if (vkMemory != VK_NULL_HANDLE) {
            vkFreeMemory(vkDevice, vkMemory, nullptr);
            vkMemory = VK_NULL_HANDLE;
        }
    }

    if (ahb != nullptr) {
        AHardwareBuffer_release(ahb);
        ahb = nullptr;
    }

    width = 0;
    height = 0;
    vkInitializedLayout = false;
}
