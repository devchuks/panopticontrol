#include "core/paths.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <system_error>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace pc {

namespace {

#ifdef _WIN32
// Reads an environment variable as UTF-16, so folder names with non-ASCII letters survive.
std::wstring env_var(const wchar_t* name) {
    wchar_t* value = nullptr;
    size_t len = 0;
    if (_wdupenv_s(&value, &len, name) != 0 || value == nullptr) {
        return {};
    }
    std::wstring result(value);
    std::free(value);
    return result;
}
#else
std::string env_var(const char* name) {
    const char* value = std::getenv(name);
    return value ? std::string(value) : std::string();
}
#endif

unsigned long current_process_id() {
#ifdef _WIN32
    return GetCurrentProcessId();
#else
    return static_cast<unsigned long>(getpid());
#endif
}

}  // namespace

fs::path default_data_dir() {
#ifdef _WIN32
    const std::wstring local = env_var(L"LOCALAPPDATA");
    if (local.empty()) {
        throw std::runtime_error("LOCALAPPDATA is not set");
    }
    return fs::path(local) / L"Panopticontrol";
#else
    const std::string xdg = env_var("XDG_DATA_HOME");
    if (!xdg.empty()) {
        return fs::path(xdg) / "panopticontrol";
    }
    const std::string home = env_var("HOME");
    if (home.empty()) {
        throw std::runtime_error("HOME is not set");
    }
    return fs::path(home) / ".local" / "share" / "panopticontrol";
#endif
}

DataDir::DataDir(fs::path root) : root_(std::move(root)) {}

void DataDir::prepare() const {
    // Guard against a bug passing "" or "C:\" here: prepare() deletes the contents of temp().
    if (root_.empty() || !root_.is_absolute() || root_ == root_.root_path()) {
        throw std::invalid_argument("unsafe data folder: '" + root_.string() + "'");
    }
    fs::create_directories(logs());
    fs::remove_all(temp());  // only ever our own temp folder
    fs::create_directories(temp());
}

fs::path DataDir::make_temp_file_path(std::string_view stem) const {
    static std::atomic<unsigned long long> counter{0};
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    std::string name(stem);
    name += '-' + std::to_string(current_process_id()) + '-' + std::to_string(now) + '-' +
            std::to_string(counter.fetch_add(1)) + ".tmp";
    return temp() / name;
}

std::uintmax_t folder_size(const fs::path& folder) {
    std::error_code ec;
    if (!fs::exists(folder, ec)) {
        return 0;
    }
    std::uintmax_t total = 0;
    fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec);
    for (const fs::recursive_directory_iterator end; !ec && it != end; it.increment(ec)) {
        std::error_code file_ec;
        if (it->is_regular_file(file_ec)) {
            const auto size = it->file_size(file_ec);
            if (!file_ec) {
                total += size;
            }
        }
    }
    return total;
}

}  // namespace pc
