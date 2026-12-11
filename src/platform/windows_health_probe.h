#pragma once

#include "core/health.h"
#include "core/stop_signal.h"

#include <windows.h>

#include <string_view>

namespace pc::platform {

std::string health_utf8(std::wstring_view value);
std::int64_t health_unix_seconds(FILETIME file_time);
std::string health_win_status(HRESULT result);

HealthBatch collect_windows_health(std::string_view source, const HealthSourceState& previous,
                                   std::int64_t now, StopSignal& stop);
int run_windows_health_probe(std::string_view source, std::string_view inherited_mapping);

}  // namespace pc::platform
