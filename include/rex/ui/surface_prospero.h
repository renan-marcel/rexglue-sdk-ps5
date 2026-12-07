/**
 * @file        rex/ui/surface_prospero.h
 * @brief       Prospero (PS5) VK_KHR_display surface wrapper
 */

#pragma once

#include <rex/platform.h>
#include <rex/ui/surface.h>

#if REX_PLATFORM_PROSPERO

namespace rex::ui {

class DisplayKHRSurface final : public Surface {
 public:
  DisplayKHRSurface(uint32_t width, uint32_t height) : width_(width), height_(height) {}
  TypeIndex GetType() const override { return kTypeIndex_DisplayKHR; }

 protected:
  bool GetSizeImpl(uint32_t& width_out, uint32_t& height_out) const override {
    width_out = width_;
    height_out = height_;
    return true;
  }

 private:
  uint32_t width_;
  uint32_t height_;
};

}  // namespace rex::ui

#endif  // REX_PLATFORM_PROSPERO
