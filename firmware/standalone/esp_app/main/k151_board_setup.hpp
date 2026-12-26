// SPDX-License-Identifier: MIT
#pragma once

#include "board_setup.hpp"
#include <driver/i2c_master.h>

namespace stackchan::standalone {
// Call once, before the screen and audio use the board.
bool restore_board_setup(i2c_master_bus_handle_t bus);
// For the turn report.
const BoardSetupBefore& board_setup_before();
} // namespace stackchan::standalone
