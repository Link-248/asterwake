/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 cerroverb
 *
 * dsl_vulkan_create_surface against stand-ins of the display calls, no GPU: the mode with the most pixels and then the
 * highest refresh is taken, a plane bound to another display is passed over, the first supported alpha mode in
 * vkcube's order is used, and the surface is made with them. */
#include "dslease_vulkan.h"

#include <stdio.h>
#include <string.h>

#define DISPLAY ((VkDisplayKHR)(uintptr_t)0x10)
#define OTHER_DISPLAY ((VkDisplayKHR)(uintptr_t)0x20)
#define MODE(n) ((VkDisplayModeKHR)(uintptr_t)(0x100 + (n)))

static const VkDisplayModePropertiesKHR modes[] = {
	{MODE(0), {{640, 480}, 60000}},
	{MODE(1), {{1080, 1240}, 59000}},
	{MODE(2), {{1080, 1240}, 60000}},
};
static VkDisplaySurfaceCreateInfoKHR made;

static VkResult get_drm_display(VkPhysicalDevice p, int32_t fd, uint32_t id, VkDisplayKHR *d)
{
	*d = (fd == 7 && id == 42) ? DISPLAY : VK_NULL_HANDLE;
	return *d ? VK_SUCCESS : VK_ERROR_UNKNOWN;
}
static VkResult acquire(VkPhysicalDevice p, int32_t fd, VkDisplayKHR d) { return VK_SUCCESS; }
static VkResult mode_props(VkPhysicalDevice p, VkDisplayKHR d, uint32_t *count, VkDisplayModePropertiesKHR *out)
{
	if (out)
		memcpy(out, modes, sizeof(modes));
	*count = 3;
	return VK_SUCCESS;
}
static VkResult plane_props(VkPhysicalDevice p, uint32_t *count, VkDisplayPlanePropertiesKHR *out)
{
	if (out) {
		out[0] = (VkDisplayPlanePropertiesKHR){OTHER_DISPLAY, 0}; /* bound to another display */
		out[1] = (VkDisplayPlanePropertiesKHR){VK_NULL_HANDLE, 3};
	}
	*count = 2;
	return VK_SUCCESS;
}
static VkResult supported(VkPhysicalDevice p, uint32_t plane, uint32_t *count, VkDisplayKHR *out)
{
	if (out)
		out[0] = DISPLAY;
	*count = 1;
	return VK_SUCCESS;
}
static VkResult caps(VkPhysicalDevice p, VkDisplayModeKHR m, uint32_t plane, VkDisplayPlaneCapabilitiesKHR *c)
{
	memset(c, 0, sizeof(*c));
	c->supportedAlpha = VK_DISPLAY_PLANE_ALPHA_PER_PIXEL_BIT_KHR | VK_DISPLAY_PLANE_ALPHA_GLOBAL_BIT_KHR;
	return VK_SUCCESS;
}
static VkResult create(VkInstance i, const VkDisplaySurfaceCreateInfoKHR *info, const VkAllocationCallbacks *a,
		       VkSurfaceKHR *s)
{
	made = *info;
	*s = (VkSurfaceKHR)(uintptr_t)0x99;
	return VK_SUCCESS;
}

static PFN_vkVoidFunction get_proc(VkInstance instance, const char *name)
{
	static const struct {
		const char *name;
		PFN_vkVoidFunction fn;
	} calls[] = {
		{"vkGetDrmDisplayEXT", (PFN_vkVoidFunction)get_drm_display},
		{"vkAcquireDrmDisplayEXT", (PFN_vkVoidFunction)acquire},
		{"vkGetDisplayModePropertiesKHR", (PFN_vkVoidFunction)mode_props},
		{"vkGetPhysicalDeviceDisplayPlanePropertiesKHR", (PFN_vkVoidFunction)plane_props},
		{"vkGetDisplayPlaneSupportedDisplaysKHR", (PFN_vkVoidFunction)supported},
		{"vkGetDisplayPlaneCapabilitiesKHR", (PFN_vkVoidFunction)caps},
		{"vkCreateDisplayPlaneSurfaceKHR", (PFN_vkVoidFunction)create},
	};
	for (size_t i = 0; i < sizeof(calls) / sizeof(calls[0]); i++)
		if (!strcmp(calls[i].name, name))
			return calls[i].fn;
	return NULL;
}

int main(void)
{
	VkDisplayKHR display = VK_NULL_HANDLE;
	VkDisplayModeParametersKHR mode;
	VkSurfaceKHR surface = VK_NULL_HANDLE;
	VkResult ret = dsl_vulkan_create_surface((VkInstance)(uintptr_t)1, (VkPhysicalDevice)(uintptr_t)2, get_proc, 7, 42,
						 &display, &mode, &surface);
	int failures = 0;
#define CHECK(c)                                                                                                       \
	do {                                                                                                           \
		if (!(c)) {                                                                                            \
			printf("FAIL: %s\n", #c);                                                                      \
			failures++;                                                                                    \
		}                                                                                                      \
	} while (0)
	CHECK(ret == VK_SUCCESS);
	CHECK(display == DISPLAY);
	CHECK(made.displayMode == MODE(2));
	CHECK(mode.visibleRegion.width == 1080 && mode.visibleRegion.height == 1240 && mode.refreshRate == 60000);
	CHECK(made.planeIndex == 1 && made.planeStackIndex == 3);
	CHECK(made.alphaMode == VK_DISPLAY_PLANE_ALPHA_GLOBAL_BIT_KHR);
	CHECK(made.imageExtent.width == 1080 && made.imageExtent.height == 1240);
	CHECK(surface == (VkSurfaceKHR)(uintptr_t)0x99);
	ret = dsl_vulkan_create_surface((VkInstance)(uintptr_t)1, (VkPhysicalDevice)(uintptr_t)2, get_proc, 7, 43, &display,
					&mode, &surface);
	CHECK(ret != VK_SUCCESS);
	printf("%s\n", failures ? "FAIL" : "PASS");
	return failures != 0;
}
