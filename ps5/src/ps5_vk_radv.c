#include "ps5_vk_radv.h"

#include <stdlib.h>

static bool enumeration_ok(VkResult result) {
    return result == VK_SUCCESS || result == VK_INCOMPLETE;
}

static uint64_t distance(uint32_t a, uint32_t b) {
    return a > b ? a - b : b - a;
}

static bool fits(VkExtent2D extent, VkExtent2D min, VkExtent2D max) {
    return extent.width >= min.width && extent.width <= max.width &&
           extent.height >= min.height && extent.height <= max.height;
}

static bool supports_plane(PFN_vkGetDisplayPlaneSupportedDisplaysKHR query, VkPhysicalDevice device,
                           uint32_t plane, VkDisplayKHR display) {
    uint32_t count = 0;
    if (query(device, plane, &count, NULL) != VK_SUCCESS || !count) return false;

    VkDisplayKHR *supported = calloc(count, sizeof *supported);
    if (!supported) return false;
    bool found = false;
    if (enumeration_ok(query(device, plane, &count, supported))) {
        for (uint32_t i = 0; i < count; ++i) {
            if (supported[i] == display) {
                found = true;
                break;
            }
        }
    }
    free(supported);
    return found;
}

bool ps5_vk_create_display_surface(VkInstance instance, VkPhysicalDevice device,
                                   VkExtent2D preferred_extent, uint32_t preferred_refresh_millihz,
                                   VkSurfaceKHR *out_surface, Ps5VkDisplayMode *out_mode) {
    if (out_mode) *out_mode = (Ps5VkDisplayMode){0};
    if (!out_surface) return false;
    *out_surface = VK_NULL_HANDLE;

    PFN_vkGetPhysicalDeviceDisplayPropertiesKHR displays_query =
        (PFN_vkGetPhysicalDeviceDisplayPropertiesKHR)vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceDisplayPropertiesKHR");
    PFN_vkGetPhysicalDeviceDisplayPlanePropertiesKHR planes_query =
        (PFN_vkGetPhysicalDeviceDisplayPlanePropertiesKHR)vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceDisplayPlanePropertiesKHR");
    PFN_vkGetDisplayModePropertiesKHR modes_query =
        (PFN_vkGetDisplayModePropertiesKHR)vkGetInstanceProcAddr(instance, "vkGetDisplayModePropertiesKHR");
    PFN_vkGetDisplayPlaneSupportedDisplaysKHR support_query =
        (PFN_vkGetDisplayPlaneSupportedDisplaysKHR)vkGetInstanceProcAddr(instance, "vkGetDisplayPlaneSupportedDisplaysKHR");
    PFN_vkGetDisplayPlaneCapabilitiesKHR caps_query =
        (PFN_vkGetDisplayPlaneCapabilitiesKHR)vkGetInstanceProcAddr(instance, "vkGetDisplayPlaneCapabilitiesKHR");
    PFN_vkCreateDisplayPlaneSurfaceKHR create_surface =
        (PFN_vkCreateDisplayPlaneSurfaceKHR)vkGetInstanceProcAddr(instance, "vkCreateDisplayPlaneSurfaceKHR");
    if (!displays_query || !planes_query || !modes_query || !support_query || !caps_query || !create_surface)
        return false;

    uint32_t display_count = 0, plane_count = 0;
    if (displays_query(device, &display_count, NULL) != VK_SUCCESS || !display_count ||
        planes_query(device, &plane_count, NULL) != VK_SUCCESS || !plane_count)
        return false;

    VkDisplayPropertiesKHR *displays = calloc(display_count, sizeof *displays);
    VkDisplayPlanePropertiesKHR *planes = calloc(plane_count, sizeof *planes);
    VkDisplaySurfaceCreateInfoKHR best = {0};
    uint32_t best_refresh = 0;
    uint64_t best_extent_delta = UINT64_MAX, best_refresh_delta = UINT64_MAX;
    if (!displays || !planes ||
        !enumeration_ok(displays_query(device, &display_count, displays)) ||
        !enumeration_ok(planes_query(device, &plane_count, planes)))
        goto cleanup;

    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(device, &props);
    for (uint32_t d = 0; d < display_count; ++d) {
        const VkDisplayPropertiesKHR *display = &displays[d];
        if (!(display->supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR)) continue;

        uint32_t mode_count = 0;
        if (modes_query(device, display->display, &mode_count, NULL) != VK_SUCCESS || !mode_count) continue;
        VkDisplayModePropertiesKHR *modes = calloc(mode_count, sizeof *modes);
        if (!modes) goto cleanup;
        if (!enumeration_ok(modes_query(device, display->display, &mode_count, modes))) {
            free(modes);
            continue;
        }

        for (uint32_t p = 0; p < plane_count; ++p) {
            if (planes[p].currentDisplay && planes[p].currentDisplay != display->display) continue;
            if (!supports_plane(support_query, device, p, display->display)) continue;

            for (uint32_t m = 0; m < mode_count; ++m) {
                const VkDisplayModeParametersKHR params = modes[m].parameters;
                VkExtent2D extent = params.visibleRegion;
                if (!extent.width || !extent.height || extent.width > props.limits.maxImageDimension2D ||
                    extent.height > props.limits.maxImageDimension2D) continue;

                uint64_t extent_delta = distance(extent.width, preferred_extent.width) +
                                        distance(extent.height, preferred_extent.height);
                uint64_t refresh_delta = distance(params.refreshRate, preferred_refresh_millihz);
                if (extent_delta > best_extent_delta ||
                    (extent_delta == best_extent_delta && refresh_delta >= best_refresh_delta)) continue;

                VkDisplayPlaneCapabilitiesKHR caps;
                if (caps_query(device, modes[m].displayMode, p, &caps) != VK_SUCCESS ||
                    !(caps.supportedAlpha & VK_DISPLAY_PLANE_ALPHA_OPAQUE_BIT_KHR) ||
                    !fits(extent, caps.minSrcExtent, caps.maxSrcExtent) ||
                    !fits(extent, caps.minDstExtent, caps.maxDstExtent)) continue;

                best = (VkDisplaySurfaceCreateInfoKHR){
                    .sType = VK_STRUCTURE_TYPE_DISPLAY_SURFACE_CREATE_INFO_KHR,
                    .displayMode = modes[m].displayMode,
                    .planeIndex = p,
                    .planeStackIndex = planes[p].currentStackIndex,
                    .transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,
                    .globalAlpha = 1.0f,
                    .alphaMode = VK_DISPLAY_PLANE_ALPHA_OPAQUE_BIT_KHR,
                    .imageExtent = extent,
                };
                best_extent_delta = extent_delta;
                best_refresh_delta = refresh_delta;
                best_refresh = params.refreshRate;
            }
        }
        free(modes);
    }

cleanup:
    free(planes);
    free(displays);
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    if (!best.displayMode || create_surface(instance, &best, NULL, &surface) != VK_SUCCESS || !surface)
        return false;
    *out_surface = surface;
    if (out_mode) *out_mode = (Ps5VkDisplayMode){best.imageExtent, best_refresh};
    return true;
}
