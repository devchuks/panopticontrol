#pragma once

#include "core/hardware.h"

namespace pc {

class WindowsHardware {
public:
    HardwareSnapshot sample();

private:
    std::chrono::steady_clock::time_point next_drive_poll_{};
    HardwareSnapshot current_;
};

}  // namespace pc
