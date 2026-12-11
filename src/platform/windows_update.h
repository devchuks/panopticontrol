#pragma once

#include "core/health.h"

namespace pc::platform {

HealthBatch collect_windows_update(std::string_view source, std::int64_t now);

}  // namespace pc::platform
