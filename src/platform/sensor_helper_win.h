#pragma once

#include "platform/unique_handle.h"

#include <chrono>
#include <optional>
#include <string>
#include <nlohmann/json.hpp>

namespace pc::platform {

std::optional<nlohmann::json> parse_sensor_sample(std::string_view text);

class SensorHelper {
public:
    ~SensorHelper();

    // Called by one service worker. At most one request can be outstanding.
    // A failed or late sample clears the cache while the helper backs off.
    const std::optional<nlohmann::json>& poll();

private:
    bool start();
    bool receive();
    void stop();

    UniqueHandle job_;
    UniqueHandle process_;
    UniqueHandle input_;
    UniqueHandle output_;
    std::string response_;
    std::optional<nlohmann::json> latest_;
    std::optional<std::chrono::steady_clock::time_point> sent_at_;
    std::chrono::steady_clock::time_point retry_at_{};
};

}  // namespace pc::platform
