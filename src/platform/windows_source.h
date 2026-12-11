#pragma once

#include "core/system_source.h"

#include <memory>

namespace pc {

class WindowsSource final : public SystemSource {
public:
    WindowsSource();
    ~WindowsSource() override;
    WindowsSource(const WindowsSource&) = delete;
    WindowsSource& operator=(const WindowsSource&) = delete;

    RawReadings sample() override;
    RawReadings sample(std::vector<AdapterCounters> adapters);
    static std::vector<AdapterCounters> sample_adapters();
    SystemInfo system_info() override;

private:
    struct Gpus;  // GPU performance counters (kept open between samples)
    std::unique_ptr<Gpus> gpus_;
};

}  // namespace pc
