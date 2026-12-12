#pragma once

#include "core/paths.h"

#include <nlohmann/json.hpp>

#include <functional>
#include <stop_token>
#include <string>

namespace pc::platform {

using NetworkReport = std::function<void(nlohmann::json)>;

nlohmann::json network_connections(const nlohmann::json& filter);
nlohmann::json network_configuration();
nlohmann::json network_wifi(bool scan, std::stop_token stop);
nlohmann::json network_discover(const std::string& adapter, std::stop_token stop);
nlohmann::json network_ping(const nlohmann::json& params, std::stop_token stop, const NetworkReport& report);
nlohmann::json network_ndt7(std::stop_token stop, const NetworkReport& report);
nlohmann::json network_srum(const DataDir& data, std::stop_token stop);
// Reads only the network part from the supplied source folder, without the battery exporter.
nlohmann::json read_srum_network(const DataDir& data, const std::filesystem::path& source,
                                std::stop_token stop);

}  // namespace pc::platform
