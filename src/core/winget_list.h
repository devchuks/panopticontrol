#pragma once

#include "core/health.h"

#include <cstdint>
#include <string_view>

namespace pc {

// Parses an already user-started list operation. This module never invokes WinGet.
HealthBatch read_winget_list(std::string_view output, std::uint32_t exit_code, std::int64_t now);

}  // namespace pc
