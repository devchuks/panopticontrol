#pragma once

#include <chrono>
#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace pc {

struct ProcessId {
    std::uint32_t pid = 0;
    std::uint64_t started = 0;
    auto operator<=>(const ProcessId&) const = default;
};

struct ProcessInput {
    std::uint32_t pid;
    std::uint32_t parent;
    std::string name;
    std::optional<std::uint64_t> started;
    std::optional<std::uint64_t> cpu_time;  // Cumulative CPU time in 100 ns units.
    std::optional<std::uint64_t> ram_bytes;
    std::string path;  // the program file; empty if Windows won't say (protected processes)
};

struct ProcessList {
    std::chrono::steady_clock::time_point captured_at;
    std::chrono::system_clock::time_point wall_time;
    std::vector<ProcessInput> items;
    unsigned logical_cpus;
};

// store_app: a Microsoft Store app. Its package is signed and checked by Windows at install; the
// .exe inside carries no signature of its own.
enum class SignatureStatus { pending, signed_file, unsigned_file, store_app, unavailable };

struct ProcessSignature {
    SignatureStatus status = SignatureStatus::unavailable;
    std::string path;
};

class ProcessSource {
public:
    virtual ~ProcessSource() = default;
    virtual std::optional<ProcessList> snapshot() = 0;

    // Can run alongside snapshot(). Implementations must reject a reused process ID.
    virtual ProcessSignature signature(ProcessId id) = 0;
};

}  // namespace pc
