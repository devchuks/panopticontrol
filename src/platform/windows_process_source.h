#pragma once

#include "core/process_source.h"

#include <map>
#include <string>

namespace pc {

class WindowsProcessSource final : public ProcessSource {
public:
    std::optional<ProcessList> snapshot() override;
    ProcessSignature signature(ProcessId id) override;

private:
    // Program paths from the last snapshot, so each process's path is looked up once, not every
    // 5 s. Only snapshot() uses it (one caller at a time).
    std::map<ProcessId, std::string> paths_;
};

}  // namespace pc
