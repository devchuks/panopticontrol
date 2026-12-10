#pragma once

#include "core/process_source.h"

namespace pc {

class WindowsProcessSource final : public ProcessSource {
public:
    std::optional<ProcessList> snapshot() override;
    ProcessSignature signature(ProcessId id) override;
};

}  // namespace pc
