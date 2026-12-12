#pragma once

#include "core/hardware.h"
#include "core/history_store.h"
#include "ipc/protocol.h"

#include <array>

namespace pc::ipc {

// Filters the display copy of a sensor sample. History still consumes the original NVML flags.
class NvidiaLimitDisplay {
public:
    void apply(nlohmann::json& sensors);
    void reset();

private:
    struct Flag {
        bool active = false;
        bool pending = false;
        void observe(bool raw);
    };

    struct Adapter {
        std::string name;
        Flag thermal;
        Flag power;
    };

    std::optional<std::int64_t> last_sample_;
    std::array<std::optional<Adapter>, 32> adapters_{};
};

nlohmann::json hardware_to_json(const HardwareSnapshot& snapshot,
                               const std::optional<nlohmann::json>& sensors = {});
nlohmann::json battery_history_to_json(HistoryStore& store, const nlohmann::json& params);

// History series from one helper sample: every temperature, plus NVIDIA thermal and power
// limits as 0/1. Series IDs are the library's sensor IDs, or /nvidia/<index>/throttle/<kind>.
std::vector<SensorSample> sensor_samples(const nlohmann::json& sensors);
// NVMe temperatures from the Windows health log, as /nvme/<disk>/temperature.
std::vector<SensorSample> nvme_samples(const std::vector<NvmeDrive>& drives);

// params: range_seconds (60 to 30 days, default 3600), max_points (10-720, default 360),
// series (optional list of IDs). Buckets are whole minutes, whole hours past 7 days.
nlohmann::json sensor_history_to_json(HistoryStore& store, const nlohmann::json& params,
                                      std::int64_t now);

}  // namespace pc::ipc
