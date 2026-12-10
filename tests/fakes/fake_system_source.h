#pragma once

#include "core/system_source.h"

#include <utility>
#include <vector>

namespace pc::test {

class FakeSystemSource final : public SystemSource {
public:
    explicit FakeSystemSource(std::vector<RawReadings> samples) : samples_(std::move(samples)) {}

    RawReadings sample() override { return samples_.at(next_sample_++); }
    SystemInfo system_info() override { return {}; }

private:
    std::vector<RawReadings> samples_;
    std::size_t next_sample_ = 0;
};

}  // namespace pc::test
