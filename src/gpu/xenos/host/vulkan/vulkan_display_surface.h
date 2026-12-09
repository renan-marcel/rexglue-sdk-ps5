/**
 * @file        gpu/xenos/host/vulkan/vulkan_display_surface.h
 * @brief       VK_KHR_display surfaces for presenting straight to a display (PS5)
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <rex/types.h>
#include "gpu/xenos/host/vulkan/vulkan_instance.h"

namespace rex::gpu::vulkan {

/**
 * Creates a VK_KHR_display surface showing a display mode of the given size.
 *
 * It takes the first display that has such a mode and a free plane able to show that display.
 * The plane's alpha mode is the first supported of opaque, global, premultiplied and per-pixel.
 *
 * @return VK_SUCCESS, or the error that stopped it. Each reason is logged.
 */
VkResult CreateDisplayKHRSurface(const VulkanInstance::Functions& ifn, VkInstance instance,
                                 VkPhysicalDevice physical_device, u32 width, u32 height,
                                 VkSurfaceKHR& surface_out);

}  // namespace rex::gpu::vulkan
