/**
 * @file        rex/input/prospero/prospero_pad_input_driver.h
 * @brief       Prospero (PS5) libScePad DualSense input driver
 */

#pragma once

#include <memory>

#include <rex/input/input_driver.h>

namespace rex::input::prospero {

std::unique_ptr<InputDriver> CreateProsperoPadInputDriver();

}  // namespace rex::input::prospero
