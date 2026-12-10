#include "core/log.h"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <stdexcept>
#include <system_error>

namespace fs = std::filesystem;

namespace pc {

namespace {

const char* level_name(LogLevel level) {
    switch (level) {
    case LogLevel::info: return "INFO ";
    case LogLevel::warn: return "WARN ";
    case LogLevel::error: return "ERROR";
    }
    return "?    ";
}

// "2026-12-10T14:03:07.123Z" (UTC, so the log reads the same in any time zone).
std::string utc_timestamp() {
    using namespace std::chrono;
    const auto now = system_clock::now();
    const std::time_t secs = system_clock::to_time_t(now);
    const auto millis = duration_cast<milliseconds>(now.time_since_epoch()).count() % 1000;
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &secs);
#else
    gmtime_r(&secs, &tm);
#endif
    char buf[96];  // fits even if every field were a full-size int (GCC checks this)
    std::snprintf(buf, sizeof buf, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", tm.tm_year + 1900,
                  tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec,
                  static_cast<int>(millis));
    return buf;
}

}  // namespace

RotatingLog::RotatingLog(LogConfig config) : config_(std::move(config)) {
    if (config_.max_files < 1 || config_.max_file_bytes < max_line_bytes + 64) {
        throw std::invalid_argument("log limits too small");
    }
    fs::create_directories(config_.dir);
    std::lock_guard lock(mutex_);
    open_current_locked();
}

fs::path RotatingLog::file_path(int index) const {
    if (index == 0) {
        return config_.dir / (config_.base_name + ".log");
    }
    return config_.dir / (config_.base_name + "." + std::to_string(index) + ".log");
}

void RotatingLog::open_current_locked() {
    const fs::path path = file_path(0);
    std::error_code ec;
    const auto size = fs::file_size(path, ec);
    current_bytes_ = ec ? 0 : size;  // append to an existing file from an earlier run
    out_.open(path, std::ios::binary | std::ios::app);
    if (!out_) {
        throw std::runtime_error("cannot open log file " + path.string());
    }
}

void RotatingLog::rotate_locked() {
    out_.close();  // Windows can't rename a file that is still open
    std::error_code ec;
    fs::remove(file_path(config_.max_files - 1), ec);  // the oldest file goes
    for (int i = config_.max_files - 2; i >= 0; --i) {
        if (fs::exists(file_path(i), ec)) {
            fs::rename(file_path(i), file_path(i + 1), ec);
        }
    }
    open_current_locked();
}

void RotatingLog::write(LogLevel level, std::string_view message) {
    if (message.size() > max_line_bytes) {
        message = message.substr(0, max_line_bytes);
    }
    std::string line = utc_timestamp();
    line += ' ';
    line += level_name(level);
    line += ' ';
    line += message;
    line += '\n';

    std::lock_guard lock(mutex_);
    if (current_bytes_ + line.size() > config_.max_file_bytes) {
        rotate_locked();
    }
    out_.write(line.data(), static_cast<std::streamsize>(line.size()));
    out_.flush();  // log lines are rare; flushing keeps them if the process is killed
    current_bytes_ += line.size();
}

}  // namespace pc
