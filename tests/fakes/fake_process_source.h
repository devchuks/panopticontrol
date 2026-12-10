#pragma once

#include "core/process_source.h"

#include <functional>
#include <utility>
#include <vector>

namespace pc::test {

class FakeProcessSource final : public ProcessSource {
public:
    explicit FakeProcessSource(std::vector<ProcessList> lists) : lists_(std::move(lists)) {}

    std::optional<ProcessList> snapshot() override { return lists_.at(next_++); }
    ProcessSignature signature(ProcessId id) override {
        return check ? check(id) : ProcessSignature{SignatureStatus::unsigned_file, {}};
    }

    std::function<ProcessSignature(ProcessId)> check;

private:
    std::vector<ProcessList> lists_;
    std::size_t next_ = 0;
};

}  // namespace pc::test
