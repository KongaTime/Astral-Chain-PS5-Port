/* Direct-display window adapter for the upstream Vulkan runtime. */
#include "gfx_wsys.h"
#include "host.h"
#include "ps5_vk_radv.h"
#include "ui/menu.h"

static uint64_t display_extent;

int gfx_window_vk_extensions(const char **out, int max) {
    if (max < 2) rt_fatal("gfx: insufficient room for the direct-display Vulkan extensions");
    out[0] = VK_KHR_SURFACE_EXTENSION_NAME;
    out[1] = VK_KHR_DISPLAY_EXTENSION_NAME;
    return 2;
}

static VkSurfaceKHR open_surface(VkInstance instance, VkPhysicalDevice device, Ps5VkDisplayMode *mode) {
    int width, height;
    gfx_cfg_window_size(&width, &height);
    VkExtent2D preferred = {(uint32_t)width, (uint32_t)height};
    VkSurfaceKHR surface;
    return ps5_vk_create_display_surface(instance, device, preferred, 60000, &surface, mode)
           ? surface : VK_NULL_HANDLE;
}

static void save_display_extent(VkExtent2D extent) {
    uint64_t packed = ((uint64_t)extent.width << 32) | extent.height;
    __atomic_store_n(&display_extent, packed, __ATOMIC_RELEASE);
}

int gfx_window_vk_presentable(VkInstance instance, VkPhysicalDevice device, uint32_t family) {
    Ps5VkDisplayMode mode;
    VkSurfaceKHR surface = open_surface(instance, device, &mode);
    if (!surface) return 0;

    VkBool32 supported = VK_FALSE;
    VkResult result = vkGetPhysicalDeviceSurfaceSupportKHR(device, family, surface, &supported);
    vkDestroySurfaceKHR(instance, surface, NULL);
    if (result != VK_SUCCESS || !supported) return 0;
    save_display_extent(mode.extent);
    return 1;
}

int wsys_open(void) { return 1; }

VkSurfaceKHR wsys_surface(VkInstance instance, VkPhysicalDevice device) {
    Ps5VkDisplayMode mode;
    VkSurfaceKHR surface = open_surface(instance, device, &mode);
    if (!surface) {
        rt_log("gfx: no compatible Vulkan display mode and plane");
        return VK_NULL_HANDLE;
    }

    save_display_extent(mode.extent);
    gfx_window_set_refresh(mode.refresh_millihz / 1000.0);
    return surface;
}

void wsys_client_size(int *width, int *height) {
    uint64_t extent = __atomic_load_n(&display_extent, __ATOMIC_ACQUIRE);
    *width = (int)(extent >> 32);
    *height = (int)(uint32_t)extent;
}

int gfx_window_monitor_size(int *width, int *height) {
    wsys_client_size(width, height);
    return *width != 0 && *height != 0;
}

int gfx_display_height(void) {
    return (int)(uint32_t)__atomic_load_n(&display_extent, __ATOMIC_ACQUIRE);
}

unsigned gfx_window_dpi(void) { return 96; }
void gfx_window_request_close(void) { gfx_window_closed(); }

/* The display mode stays fixed until the graphics window is recreated. */
void gfx_window_apply_settings(void) {}
void wsys_resize(int width, int height) { (void)width; (void)height; }
int wsys_minimized(void) { return 0; }
void wsys_probe_focus(int in) { gfx_window_focus_changed(in); }
void wsys_probe_escape(void) {}
int wsys_probe_click(int where) { (void)where; return 0; }
