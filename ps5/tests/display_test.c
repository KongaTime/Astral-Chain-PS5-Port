#include "ps5_vk_radv.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define DISPLAY ((VkDisplayKHR)(uintptr_t)1)
#define MODE_120 ((VkDisplayModeKHR)(uintptr_t)2)
#define MODE_5994 ((VkDisplayModeKHR)(uintptr_t)3)
#define MODE_60 ((VkDisplayModeKHR)(uintptr_t)4)
#define SURFACE ((VkSurfaceKHR)(uintptr_t)5)
#define INSTANCE ((VkInstance)(uintptr_t)6)
#define DEVICE ((VkPhysicalDevice)(uintptr_t)7)

static bool missing_proc, empty_display, reject_60, reject_all, fail_creation;
static unsigned creates;
static VkDisplaySurfaceCreateInfoKHR selected;

static VKAPI_ATTR VkResult VKAPI_CALL displays(VkPhysicalDevice device, uint32_t *count, VkDisplayPropertiesKHR *out) {
    assert(device == DEVICE);
    *count = empty_display ? 0 : 1;
    if (out && *count) {
        out[0] = (VkDisplayPropertiesKHR){
            .display = DISPLAY, .supportedTransforms = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,
        };
    }
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL planes(VkPhysicalDevice device, uint32_t *count, VkDisplayPlanePropertiesKHR *out) {
    assert(device == DEVICE);
    *count = 2;
    if (out) {
        out[0] = (VkDisplayPlanePropertiesKHR){.currentStackIndex = 0};
        out[1] = (VkDisplayPlanePropertiesKHR){.currentDisplay = DISPLAY, .currentStackIndex = 1};
    }
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL supports(VkPhysicalDevice device, uint32_t plane, uint32_t *count, VkDisplayKHR *out) {
    assert(device == DEVICE);
    *count = plane == 1 ? 1 : 0;
    if (out && *count) out[0] = DISPLAY;
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL modes(VkPhysicalDevice device, VkDisplayKHR display, uint32_t *count,
                                           VkDisplayModePropertiesKHR *out) {
    assert(device == DEVICE && display == DISPLAY);
    *count = 3;
    if (out) {
        out[0] = (VkDisplayModePropertiesKHR){MODE_120, {{1920, 1080}, 120000}};
        out[1] = (VkDisplayModePropertiesKHR){MODE_5994, {{1920, 1080}, 59940}};
        out[2] = (VkDisplayModePropertiesKHR){MODE_60, {{1920, 1080}, 60000}};
        return VK_INCOMPLETE;
    }
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL caps(VkPhysicalDevice device, VkDisplayModeKHR mode, uint32_t plane,
                                          VkDisplayPlaneCapabilitiesKHR *out) {
    assert(device == DEVICE && plane == 1);
    *out = (VkDisplayPlaneCapabilitiesKHR){
        .supportedAlpha = VK_DISPLAY_PLANE_ALPHA_OPAQUE_BIT_KHR,
        .maxSrcExtent = {3840, 2160}, .maxDstExtent = {3840, 2160},
    };
    if (reject_all || (reject_60 && mode == MODE_60)) out->maxDstExtent.width = 1280;
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL create(VkInstance instance, const VkDisplaySurfaceCreateInfoKHR *info,
                                            const VkAllocationCallbacks *allocator, VkSurfaceKHR *out) {
    assert(instance == INSTANCE && allocator == NULL);
    ++creates;
    selected = *info;
    if (fail_creation) return VK_ERROR_INITIALIZATION_FAILED;
    *out = SURFACE;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceProperties(VkPhysicalDevice device, VkPhysicalDeviceProperties *out) {
    assert(device == DEVICE);
    *out = (VkPhysicalDeviceProperties){.limits.maxImageDimension2D = 8192};
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance instance, const char *name) {
    assert(instance == INSTANCE);
    if (!strcmp(name, "vkGetPhysicalDeviceDisplayPropertiesKHR")) return (PFN_vkVoidFunction)displays;
    if (!strcmp(name, "vkGetPhysicalDeviceDisplayPlanePropertiesKHR")) return (PFN_vkVoidFunction)planes;
    if (!strcmp(name, "vkGetDisplayModePropertiesKHR")) return (PFN_vkVoidFunction)modes;
    if (!strcmp(name, "vkGetDisplayPlaneSupportedDisplaysKHR")) return (PFN_vkVoidFunction)supports;
    if (!strcmp(name, "vkGetDisplayPlaneCapabilitiesKHR")) return (PFN_vkVoidFunction)caps;
    if (!missing_proc && !strcmp(name, "vkCreateDisplayPlaneSurfaceKHR")) return (PFN_vkVoidFunction)create;
    return NULL;
}

static bool open_display(VkSurfaceKHR *surface, Ps5VkDisplayMode *mode) {
    return ps5_vk_create_display_surface(INSTANCE, DEVICE, (VkExtent2D){1920, 1080}, 60000, surface, mode);
}

static void expect_failure(unsigned expected_creates) {
    VkSurfaceKHR surface = SURFACE;
    Ps5VkDisplayMode mode = {{1920, 1080}, 60000};
    assert(!open_display(&surface, &mode));
    assert(surface == VK_NULL_HANDLE && mode.extent.width == 0 && mode.extent.height == 0 && mode.refresh_millihz == 0);
    assert(creates == expected_creates);
}

int main(void) {
    VkSurfaceKHR surface;
    Ps5VkDisplayMode mode;
    assert(open_display(&surface, &mode));
    assert(surface == SURFACE && selected.displayMode == MODE_60 && creates == 1);
    assert(selected.planeIndex == 1 && selected.planeStackIndex == 1);
    assert(mode.extent.width == 1920 && mode.extent.height == 1080 && mode.refresh_millihz == 60000);

    reject_60 = true;
    assert(open_display(&surface, &mode));
    assert(selected.displayMode == MODE_5994 && mode.refresh_millihz == 59940 && creates == 2);

    reject_all = true;
    expect_failure(2);
    reject_all = false;

    fail_creation = true;
    expect_failure(3);
    fail_creation = false;

    empty_display = true;
    expect_failure(3);
    empty_display = false;

    missing_proc = true;
    expect_failure(3);

    puts("Direct-display tests passed");
    return 0;
}
