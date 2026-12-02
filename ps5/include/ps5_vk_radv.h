#ifndef AC_PS5_VK_RADV_H
#define AC_PS5_VK_RADV_H

#include <stdbool.h>
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    VkExtent2D extent;
    uint32_t refresh_millihz;
} Ps5VkDisplayMode;

/* Requires VK_KHR_surface and VK_KHR_display on the instance. */
bool ps5_vk_create_display_surface(VkInstance instance, VkPhysicalDevice device,
                                   VkExtent2D preferred_extent, uint32_t preferred_refresh_millihz,
                                   VkSurfaceKHR *out_surface, Ps5VkDisplayMode *out_mode);

#ifdef __cplusplus
}
#endif

#endif
