#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>

namespace pc {

enum class LogLevel { info, warn, error };

struct LogConfig {
    std::filesystem::path dir;                         // folder the log files live in
    std::string base_name = "panopticontrol";          // -> panopticontrol.log, panopticontrol.1.log, ...
    std::uintmax_t max_file_bytes = 5ull * 1024 * 1024;  // 5 MB per file
    int max_files = 5;                                 // current file + 4 older ones
};

// A log with a hard size cap: at most max_files files of at most max_file_bytes each.
// When the current file would go over its size, the files shift down one place
// (.log -> .1.log -> .2.log ...) and the oldest one is deleted.
// Thread-safe; writes go straight to disk (no background thread).
class RotatingLog {
public:
    // Longest line kept; longer messages are cut. Keeps every file under its cap.
    static constexpr std::size_t max_line_bytes = 4096;

    explicit RotatingLog(LogConfig config);

    void write(LogLevel level, std::string_view message);
    void info(std::string_view message) { write(LogLevel::info, message); }
    void warn(std::string_view message) { write(LogLevel::warn, message); }
    void error(std::string_view message) { write(LogLevel::error, message); }

    // Path of file number `index` (0 = the current file).
    std::filesystem::path file_path(int index) const;

private:
    void open_current_locked();
    void rotate_locked();

    LogConfig config_;
    std::mutex mutex_;
    std::ofstream out_;
    std::uintmax_t current_bytes_ = 0;
};

}  // namespace pc
