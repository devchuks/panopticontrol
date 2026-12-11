#pragma once

#include "core/health.h"

namespace pc::platform {

HealthBatch read_windows_security(std::int64_t now);
HealthBatch read_windows_diagnostics(std::int64_t now);
HealthBatch read_slowdown_sample(std::int64_t now);
HealthBatch read_disk_capacity(std::int64_t now);

}  // namespace pc::platform
