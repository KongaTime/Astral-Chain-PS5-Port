#include "ps5_launcher_video.h"
#include "ps5_platform.h"
#include "ps5_vk_radv.h"

#include <stdlib.h>
#include <string.h>

struct Ps5LauncherVideo {
    VkInstance instance;
    VkPhysicalDevice physical;
    VkDevice device;
    VkQueue queue;
    uint32_t family;
    VkSurfaceKHR surface;
    VkSwapchainKHR swapchain;
    VkExtent2D extent;
    VkFormat format;
    VkImage *images;
    VkSemaphore *present;
    uint32_t image_count;
    VkSemaphore acquire;
    VkFence fence;
    VkCommandPool pool;
    VkCommandBuffer command;
    VkBuffer staging;
    VkDeviceMemory memory;
    uint32_t *mapped;
    VkDeviceSize bytes;
};

static bool create_device(Ps5LauncherVideo *v) {
    const char *extensions[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_DISPLAY_EXTENSION_NAME};
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "Astral Chain Launcher", .apiVersion = VK_API_VERSION_1_3};
    VkInstanceCreateInfo instance = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app, .enabledExtensionCount = 2, .ppEnabledExtensionNames = extensions};
    if (vkCreateInstance(&instance, NULL, &v->instance) != VK_SUCCESS) return false;
    uint32_t count = 0;
    if (vkEnumeratePhysicalDevices(v->instance, &count, NULL) != VK_SUCCESS || !count) return false;
    VkPhysicalDevice *physical = calloc(count, sizeof *physical);
    if (!physical) return false;
    VkResult result = vkEnumeratePhysicalDevices(v->instance, &count, physical);
    if (result == VK_SUCCESS) v->physical = physical[0];
    free(physical);
    if (!v->physical) return false;
    Ps5VkDisplayMode mode;
    if (!ps5_vk_create_display_surface(v->instance, v->physical,
            (VkExtent2D){1920, 1080}, 60000, &v->surface, &mode)) return false;
    v->extent = mode.extent;

    vkGetPhysicalDeviceQueueFamilyProperties(v->physical, &count, NULL);
    VkQueueFamilyProperties *families = calloc(count, sizeof *families);
    if (!families) return false;
    vkGetPhysicalDeviceQueueFamilyProperties(v->physical, &count, families);
    v->family = UINT32_MAX;
    for (uint32_t i = 0; i < count; ++i) {
        VkBool32 supported = VK_FALSE;
        if ((families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) &&
            vkGetPhysicalDeviceSurfaceSupportKHR(v->physical, i, v->surface, &supported) == VK_SUCCESS && supported) {
            v->family = i;
            break;
        }
    }
    free(families);
    if (v->family == UINT32_MAX) return false;
    float priority = 1;
    VkDeviceQueueCreateInfo queue = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = v->family, .queueCount = 1, .pQueuePriorities = &priority};
    const char *device_extensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkDeviceCreateInfo device = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue,
        .enabledExtensionCount = 1, .ppEnabledExtensionNames = device_extensions};
    if (vkCreateDevice(v->physical, &device, NULL, &v->device) != VK_SUCCESS) return false;
    vkGetDeviceQueue(v->device, v->family, 0, &v->queue);
    return true;
}

static bool create_swapchain(Ps5LauncherVideo *v) {
    VkSurfaceCapabilitiesKHR caps;
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(v->physical, v->surface, &caps) != VK_SUCCESS ||
        !(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) return false;
    uint32_t count = 0;
    if (vkGetPhysicalDeviceSurfaceFormatsKHR(v->physical, v->surface, &count, NULL) != VK_SUCCESS || !count)
        return false;
    VkSurfaceFormatKHR *formats = calloc(count, sizeof *formats);
    if (!formats) return false;
    VkResult result = vkGetPhysicalDeviceSurfaceFormatsKHR(v->physical, v->surface, &count, formats);
    VkSurfaceFormatKHR selected = {0};
    if (result == VK_SUCCESS) {
        for (uint32_t i = 0; i < count; ++i) {
            if (formats[i].format == VK_FORMAT_B8G8R8A8_UNORM ||
                formats[i].format == VK_FORMAT_B8G8R8A8_SRGB) {
                selected = formats[i];
                break;
            }
        }
    }
    free(formats);
    if (!selected.format) return false;
    v->format = selected.format;
    if (caps.currentExtent.width != UINT32_MAX) v->extent = caps.currentExtent;
    count = caps.minImageCount + 1;
    if (caps.maxImageCount && count > caps.maxImageCount) count = caps.maxImageCount;
    VkSwapchainCreateInfoKHR swapchain = {.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
        .surface = v->surface, .minImageCount = count, .imageFormat = selected.format,
        .imageColorSpace = selected.colorSpace, .imageExtent = v->extent, .imageArrayLayers = 1,
        .imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT, .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .preTransform = caps.currentTransform, .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
        .presentMode = VK_PRESENT_MODE_FIFO_KHR, .clipped = VK_TRUE};
    if (vkCreateSwapchainKHR(v->device, &swapchain, NULL, &v->swapchain) != VK_SUCCESS) return false;
    if (vkGetSwapchainImagesKHR(v->device, v->swapchain, &v->image_count, NULL) != VK_SUCCESS ||
        !v->image_count) return false;
    v->images = calloc(v->image_count, sizeof *v->images);
    v->present = calloc(v->image_count, sizeof *v->present);
    if (!v->images || !v->present) return false;
    if (vkGetSwapchainImagesKHR(v->device, v->swapchain, &v->image_count, v->images) != VK_SUCCESS) return false;
    VkSemaphoreCreateInfo semaphore = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    if (vkCreateSemaphore(v->device, &semaphore, NULL, &v->acquire) != VK_SUCCESS) return false;
    for (uint32_t i = 0; i < v->image_count; ++i)
        if (vkCreateSemaphore(v->device, &semaphore, NULL, &v->present[i]) != VK_SUCCESS) return false;
    VkFenceCreateInfo fence = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
    return vkCreateFence(v->device, &fence, NULL, &v->fence) == VK_SUCCESS;
}

static bool create_upload(Ps5LauncherVideo *v) {
    v->bytes = (VkDeviceSize)v->extent.width * v->extent.height * 4;
    VkBufferCreateInfo buffer = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = v->bytes, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    if (vkCreateBuffer(v->device, &buffer, NULL, &v->staging) != VK_SUCCESS) return false;
    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(v->device, v->staging, &requirements);
    VkPhysicalDeviceMemoryProperties memory;
    vkGetPhysicalDeviceMemoryProperties(v->physical, &memory);
    uint32_t type = UINT32_MAX;
    const VkMemoryPropertyFlags flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0; i < memory.memoryTypeCount; ++i) {
        if ((requirements.memoryTypeBits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & flags) == flags) {
            type = i;
            break;
        }
    }
    if (type == UINT32_MAX) return false;
    VkMemoryAllocateInfo allocation = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = requirements.size, .memoryTypeIndex = type};
    if (vkAllocateMemory(v->device, &allocation, NULL, &v->memory) != VK_SUCCESS ||
        vkBindBufferMemory(v->device, v->staging, v->memory, 0) != VK_SUCCESS ||
        vkMapMemory(v->device, v->memory, 0, v->bytes, 0, (void **)&v->mapped) != VK_SUCCESS) return false;
    VkCommandPoolCreateInfo pool = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .queueFamilyIndex = v->family, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT};
    if (vkCreateCommandPool(v->device, &pool, NULL, &v->pool) != VK_SUCCESS) return false;
    VkCommandBufferAllocateInfo command = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = v->pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    return vkAllocateCommandBuffers(v->device, &command, &v->command) == VK_SUCCESS;
}

Ps5LauncherVideo *ps5_launcher_video_open(void) {
    Ps5LauncherVideo *v = calloc(1, sizeof *v);
    if (!v) return NULL;
    if (create_device(v) && create_swapchain(v) && create_upload(v)) return v;
    ps5_log("[LAUNCHER] Vulkan display initialization failed");
    ps5_launcher_video_close(v);
    return NULL;
}

uint32_t ps5_launcher_video_width(const Ps5LauncherVideo *v) { return v->extent.width; }
uint32_t ps5_launcher_video_height(const Ps5LauncherVideo *v) { return v->extent.height; }

bool ps5_launcher_video_present(Ps5LauncherVideo *v, const uint32_t *pixels) {
    if (vkWaitForFences(v->device, 1, &v->fence, VK_TRUE, UINT64_MAX) != VK_SUCCESS) return false;
    uint32_t image;
    VkResult result = vkAcquireNextImageKHR(v->device, v->swapchain, UINT64_MAX, v->acquire, VK_NULL_HANDLE, &image);
    if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) return false;
    memcpy(v->mapped, pixels, (size_t)v->bytes);
    if (vkResetCommandBuffer(v->command, 0) != VK_SUCCESS) return false;
    VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    if (vkBeginCommandBuffer(v->command, &begin) != VK_SUCCESS) return false;
    VkImageMemoryBarrier barrier = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = v->images[image],
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(v->command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 0, NULL, 0, NULL, 1, &barrier);
    VkBufferImageCopy copy = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        .imageExtent = {v->extent.width, v->extent.height, 1}};
    vkCmdCopyBufferToImage(v->command, v->staging, v->images[image], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = 0;
    vkCmdPipelineBarrier(v->command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
        0, 0, NULL, 0, NULL, 1, &barrier);
    if (vkEndCommandBuffer(v->command) != VK_SUCCESS) return false;
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .waitSemaphoreCount = 1, .pWaitSemaphores = &v->acquire, .pWaitDstStageMask = &stage,
        .commandBufferCount = 1, .pCommandBuffers = &v->command,
        .signalSemaphoreCount = 1, .pSignalSemaphores = &v->present[image]};
    if (vkResetFences(v->device, 1, &v->fence) != VK_SUCCESS ||
        vkQueueSubmit(v->queue, 1, &submit, v->fence) != VK_SUCCESS) return false;
    VkPresentInfoKHR present = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
        .waitSemaphoreCount = 1, .pWaitSemaphores = &v->present[image], .swapchainCount = 1,
        .pSwapchains = &v->swapchain, .pImageIndices = &image};
    result = vkQueuePresentKHR(v->queue, &present);
    return result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR;
}

void ps5_launcher_video_close(Ps5LauncherVideo *v) {
    if (!v) return;
    if (v->device) {
        vkDeviceWaitIdle(v->device);
        if (v->mapped) vkUnmapMemory(v->device, v->memory);
        if (v->pool) vkDestroyCommandPool(v->device, v->pool, NULL);
        if (v->staging) vkDestroyBuffer(v->device, v->staging, NULL);
        if (v->memory) vkFreeMemory(v->device, v->memory, NULL);
        if (v->fence) vkDestroyFence(v->device, v->fence, NULL);
        if (v->acquire) vkDestroySemaphore(v->device, v->acquire, NULL);
        for (uint32_t i = 0; v->present && i < v->image_count; ++i)
            if (v->present[i]) vkDestroySemaphore(v->device, v->present[i], NULL);
        if (v->swapchain) vkDestroySwapchainKHR(v->device, v->swapchain, NULL);
        vkDestroyDevice(v->device, NULL);
    }
    if (v->surface) vkDestroySurfaceKHR(v->instance, v->surface, NULL);
    if (v->instance) vkDestroyInstance(v->instance, NULL);
    free(v->images);
    free(v->present);
    free(v);
}
