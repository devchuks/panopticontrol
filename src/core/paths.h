#pragma once

#include <cstdint>
#include <filesystem>
#include <string_view>

namespace pc {

// The default data folder: %LOCALAPPDATA%\Panopticontrol on Windows,
// $XDG_DATA_HOME/panopticontrol (or ~/.local/share/panopticontrol) on Linux.
// Only computes the path; creates nothing.
std::filesystem::path default_data_dir();

// The app's data folder. Every file the app writes lives under root().
// The root is a parameter so tests can point it at a folder inside the build directory.
class DataDir {
public:
    explicit DataDir(std::filesystem::path root);

    const std::filesystem::path& root() const { return root_; }
    std::filesystem::path logs() const { return root_ / "logs"; }
    std::filesystem::path temp() const { return root_ / "temp"; }

    // Creates root, logs and temp, and empties temp (left over from a crash).
    // Throws std::invalid_argument for a root that looks unsafe (empty, relative or a drive root).
    void prepare() const;

    // The ONLY way the app may get a path for a temporary file: always inside temp().
    // Returns a new, unique path; it does not create the file.
    std::filesystem::path make_temp_file_path(std::string_view stem) const;

private:
    std::filesystem::path root_;
};

// Total size in bytes of all regular files under `folder` (0 if it doesn't exist).
// Files that vanish or can't be read during the walk are skipped.
std::uintmax_t folder_size(const std::filesystem::path& folder);

}  // namespace pc
