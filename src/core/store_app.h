#pragma once

#include <string_view>

namespace pc {

// True if `path` (UTF-8) is inside the Microsoft Store's protected app folder:
// "X:\Program Files\WindowsApps\..." or "X:\WindowsApps\..." (apps moved to another drive).
// Store apps are signed as a whole package, which Windows checks at install, so their .exe files
// have no signature of their own. A folder name alone proves nothing (anyone can make a folder
// called WindowsApps elsewhere), so callers also check that Windows runs the process as a package.
inline bool in_store_app_folder(std::string_view path) {
    if (path.size() < 3 || path[1] != ':' || (path[2] != '\\' && path[2] != '/')) {
        return false;
    }
    const auto starts_with = [&](std::string_view prefix) {
        if (path.size() <= 3 + prefix.size()) {
            return false;
        }
        for (std::size_t i = 0; i < prefix.size(); ++i) {
            char c = path[3 + i];
            if (c == '/') {
                c = '\\';
            }
            if (c >= 'A' && c <= 'Z') {
                c = static_cast<char>(c - 'A' + 'a');
            }
            if (c != prefix[i]) {
                return false;
            }
        }
        return true;
    };
    return starts_with("program files\\windowsapps\\") || starts_with("windowsapps\\");
}

}  // namespace pc
