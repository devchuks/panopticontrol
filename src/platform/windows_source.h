#pragma once

#include "core/system_source.h"

namespace pc {

class WindowsSource final : public SystemSource {
public:
    RawReadings sample() override;
    SystemInfo system_info() override;
};

}  // namespace pc
