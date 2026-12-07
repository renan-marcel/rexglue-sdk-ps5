/**
 * @file        rex/ui/surface_nx.h
 * @brief       Horizon (NX) nn::vi layer surface (N2, 2026-10-06)
 */

#pragma once

#include <rex/platform.h>
#include <rex/ui/surface.h>

#if REX_PLATFORM_NX

namespace rex::ui {

// nn::vi::NativeWindowHandle of an nn::vi layer; consumed by vkCreateViSurfaceNN.
class ViNNSurface final : public Surface {
 public:
  ViNNSurface(void* native_window, uint32_t width, uint32_t height)
      : native_window_(native_window), width_(width), height_(height) {}
  TypeIndex GetType() const override { return kTypeIndex_ViNN; }
  void* native_window() const { return native_window_; }

 protected:
  bool GetSizeImpl(uint32_t& width_out, uint32_t& height_out) const override {
    width_out = width_;
    height_out = height_;
    return true;
  }

 private:
  void* native_window_;
  uint32_t width_;
  uint32_t height_;
};

}  // namespace rex::ui

#endif  // REX_PLATFORM_NX
