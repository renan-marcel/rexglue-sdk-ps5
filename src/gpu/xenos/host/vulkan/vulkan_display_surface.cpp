/**
 * @file        gpu/xenos/host/vulkan/vulkan_display_surface.cpp
 * @brief       VK_KHR_display surfaces for presenting straight to a display (PS5)
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <rex/platform.h>

// VK_KHR_display is only requested and used on PS5 (see vulkan_instance.cpp), so the file is empty
// elsewhere: the Vulkan loader on the host does not expose its entry points.
#if REX_PLATFORM_PROSPERO

#include "gpu/xenos/host/vulkan/vulkan_display_surface.h"

#include <algorithm>
#include <format>
#include <string>
#include <vector>

#include <rex/logging/log_category.h>

namespace rex::gpu::vulkan {

namespace {

// The display modes of a display, as "WxH" entries for the log.
std::string DescribeModes(const std::vector<VkDisplayModePropertiesKHR>& modes) {
  std::string out;
  for (const VkDisplayModePropertiesKHR& mode : modes) {
    if (!out.empty()) {
      out += ", ";
    }
    out += std::format("{}x{}", mode.parameters.visibleRegion.width,
                       mode.parameters.visibleRegion.height);
  }
  return out.empty() ? std::string("none") : out;
}

// The alpha mode for a plane: opaque when the plane can do it, since the game has no alpha.
VkDisplayPlaneAlphaFlagBitsKHR ChooseAlphaMode(const VkDisplayPlaneCapabilitiesKHR& caps) {
  constexpr VkDisplayPlaneAlphaFlagBitsKHR kPreference[] = {
      VK_DISPLAY_PLANE_ALPHA_OPAQUE_BIT_KHR,
      VK_DISPLAY_PLANE_ALPHA_GLOBAL_BIT_KHR,
      VK_DISPLAY_PLANE_ALPHA_PER_PIXEL_PREMULTIPLIED_BIT_KHR,
      VK_DISPLAY_PLANE_ALPHA_PER_PIXEL_BIT_KHR,
  };
  for (const VkDisplayPlaneAlphaFlagBitsKHR alpha : kPreference) {
    if (caps.supportedAlpha & alpha) {
      return alpha;
    }
  }
  return VK_DISPLAY_PLANE_ALPHA_OPAQUE_BIT_KHR;
}

}  // namespace

VkResult CreateDisplayKHRSurface(const VulkanInstance::Functions& ifn, VkInstance instance,
                                 VkPhysicalDevice physical_device, u32 width, u32 height,
                                 VkSurfaceKHR& surface_out) {
  u32 display_count = 0;
  if (ifn.vkGetPhysicalDeviceDisplayPropertiesKHR(physical_device, &display_count, nullptr) !=
          VK_SUCCESS ||
      display_count == 0) {
    REXGPU_WARN("VK_KHR_display: the device reports no displays");
    return VK_ERROR_SURFACE_LOST_KHR;
  }
  std::vector<VkDisplayPropertiesKHR> displays(display_count);
  if (ifn.vkGetPhysicalDeviceDisplayPropertiesKHR(physical_device, &display_count,
                                                  displays.data()) != VK_SUCCESS) {
    return VK_ERROR_SURFACE_LOST_KHR;
  }

  u32 plane_count = 0;
  if (ifn.vkGetPhysicalDeviceDisplayPlanePropertiesKHR(physical_device, &plane_count, nullptr) !=
          VK_SUCCESS ||
      plane_count == 0) {
    REXGPU_WARN("VK_KHR_display: the device reports no display planes");
    return VK_ERROR_SURFACE_LOST_KHR;
  }
  std::vector<VkDisplayPlanePropertiesKHR> planes(plane_count);
  if (ifn.vkGetPhysicalDeviceDisplayPlanePropertiesKHR(physical_device, &plane_count,
                                                       planes.data()) != VK_SUCCESS) {
    return VK_ERROR_SURFACE_LOST_KHR;
  }

  for (const VkDisplayPropertiesKHR& display : displays) {
    u32 mode_count = 0;
    if (ifn.vkGetDisplayModePropertiesKHR(physical_device, display.display, &mode_count,
                                          nullptr) != VK_SUCCESS ||
        mode_count == 0) {
      continue;
    }
    std::vector<VkDisplayModePropertiesKHR> modes(mode_count);
    if (ifn.vkGetDisplayModePropertiesKHR(physical_device, display.display, &mode_count,
                                          modes.data()) != VK_SUCCESS) {
      continue;
    }
    const auto mode_it = std::ranges::find_if(modes, [&](const VkDisplayModePropertiesKHR& mode) {
      return mode.parameters.visibleRegion.width == width &&
             mode.parameters.visibleRegion.height == height;
    });
    if (mode_it == modes.end()) {
      REXGPU_WARN("VK_KHR_display: display '{}' has no {}x{} mode, its modes are {}",
                  display.displayName ? display.displayName : "?", width, height,
                  DescribeModes(modes));
      continue;
    }

    for (u32 plane_index = 0; plane_index < plane_count; ++plane_index) {
      const VkDisplayPlanePropertiesKHR& plane = planes[plane_index];
      // A plane showing another display is in use.
      if (plane.currentDisplay != VK_NULL_HANDLE && plane.currentDisplay != display.display) {
        continue;
      }
      u32 supported_count = 0;
      if (ifn.vkGetDisplayPlaneSupportedDisplaysKHR(physical_device, plane_index,
                                                    &supported_count, nullptr) != VK_SUCCESS ||
          supported_count == 0) {
        continue;
      }
      std::vector<VkDisplayKHR> supported(supported_count);
      if (ifn.vkGetDisplayPlaneSupportedDisplaysKHR(physical_device, plane_index,
                                                    &supported_count,
                                                    supported.data()) != VK_SUCCESS ||
          std::ranges::find(supported, display.display) == supported.end()) {
        continue;
      }

      VkDisplayPlaneCapabilitiesKHR caps{};
      if (ifn.vkGetDisplayPlaneCapabilitiesKHR(physical_device, mode_it->displayMode,
                                               plane_index, &caps) != VK_SUCCESS) {
        continue;
      }

      VkDisplaySurfaceCreateInfoKHR create_info{};
      create_info.sType = VK_STRUCTURE_TYPE_DISPLAY_SURFACE_CREATE_INFO_KHR;
      create_info.displayMode = mode_it->displayMode;
      create_info.planeIndex = plane_index;
      create_info.planeStackIndex = plane.currentStackIndex;
      create_info.transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
      create_info.globalAlpha = 1.0f;
      create_info.alphaMode = ChooseAlphaMode(caps);
      create_info.imageExtent = {width, height};

      const VkResult result = ifn.vkCreateDisplayPlaneSurfaceKHR(instance, &create_info, nullptr,
                                                                 &surface_out);
      if (result != VK_SUCCESS) {
        REXGPU_WARN("VK_KHR_display: creating the surface on plane {} failed with {}", plane_index,
                    static_cast<int>(result));
        return result;
      }
      REXGPU_INFO("VK_KHR_display: showing {}x{} on display '{}', plane {}", width, height,
                  display.displayName ? display.displayName : "?", plane_index);
      return VK_SUCCESS;
    }
  }

  REXGPU_WARN("VK_KHR_display: no display has a free plane for a {}x{} mode", width, height);
  return VK_ERROR_SURFACE_LOST_KHR;
}

}  // namespace rex::gpu::vulkan

#endif  // REX_PLATFORM_PROSPERO
