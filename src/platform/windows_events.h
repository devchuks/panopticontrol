#pragma once

#include "core/health.h"

namespace pc::platform {

HealthBatch read_windows_events(std::string_view source, const HealthSourceState& previous, std::int64_t now);
HealthBatch read_wer_reports(std::int64_t now);

}  // namespace pc::platform
