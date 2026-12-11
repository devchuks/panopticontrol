#pragma once

#include "core/network.h"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <istream>
#include <string>

namespace pc {

// Summarises the CSV that Windows writes with `powercfg /srumutil /csv` (the energy estimation
// provider of the System Resource Usage Monitor). Only rows recorded while on battery count.
// Windows does not document the energy unit, so the result gives each of the user's apps a share
// of all on-battery energy that local day, never watt-hours.
struct SrumEnergyOptions {
    std::string user_sid;           // rows owned by this SID are "the user's apps"
    std::int64_t now = 0;           // UTC Unix seconds
    int days = 7;                   // local days to keep, counting today
    std::size_t apps_per_day = 15;  // the rest are folded into "other apps"
    NetworkCalendar calendar = local_network_day;
};

constexpr std::size_t srum_energy_max_rows = 400'000;
constexpr std::size_t srum_energy_max_line = 4096;

// Never throws on bad input: an unknown header gives state "unsupported_format", and malformed
// or oversized rows are skipped and reported through "partial".
nlohmann::json summarize_srum_energy(std::istream& csv, const SrumEnergyOptions& options);

// "2026-12-04T16:03:44.0000" (UTC, as powercfg writes it) to Unix seconds.
std::optional<std::int64_t> parse_srum_time(std::string_view text);

}  // namespace pc
