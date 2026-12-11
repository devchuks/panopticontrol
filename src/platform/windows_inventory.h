#pragma once

#include "core/health.h"

namespace pc::platform {

HealthBatch read_windows_inventory(std::int64_t now);

}  // namespace pc::platform
