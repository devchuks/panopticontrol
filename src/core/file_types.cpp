#include "core/file_types.h"

#include <algorithm>
#include <array>
#include <string>
#include <unordered_map>

namespace pc {
namespace {

constexpr std::array<std::string_view, 12> category_names{
    "Video", "Audio", "Pictures", "Documents", "Archives", "Disk images",
    "Programs", "Code", "Games", "System", "Other", "No extension"};

struct Group {
    std::string_view category;
    std::string_view extensions;  // space-separated
};

constexpr std::array<Group, 10> groups{{
    {"Video", "mp4 mkv avi mov wmv webm m4v flv mpg mpeg ts m2ts 3gp vob"},
    {"Audio", "mp3 wav flac aac ogg m4a wma opus aiff mid midi"},
    {"Pictures", "jpg jpeg png gif bmp webp heic heif tif tiff raw cr2 nef arw dng psd svg ico avif"},
    {"Documents", "pdf doc docx xls xlsx ppt pptx odt ods odp txt rtf md csv epub one msg eml"},
    {"Archives", "zip 7z rar tar gz tgz bz2 xz zst cab lz4"},
    {"Disk images", "iso img vhd vhdx vmdk vdi qcow2 wim esd"},
    {"Programs", "exe dll msi msix appx sys ocx com scr cpl efi mui"},
    {"Code", "c cc cpp cxx h hpp cs java py js tsx jsx go rs dart kt swift rb php lua json xml yaml yml "
             "toml ini cmake sln vcxproj ps1 sh bat cmd pdb obj lib a o class jar whl pyc"},
    {"Games", "pak vpk bsa ba2 upk uasset umap bundle assets resource"},
    {"System", "log etl evtx dmp tmp cache db sqlite sqlite3 dat bin cat manifest mum blf regtrans-ms "
               "pf nls ttf otf fon"},
}};

const std::unordered_map<std::string, std::string_view>& lookup() {
    static const auto table = [] {
        std::unordered_map<std::string, std::string_view> t;
        for (const auto& g : groups) {
            std::string_view list = g.extensions;
            while (!list.empty()) {
                const auto space = list.find(' ');
                const auto word = list.substr(0, space);
                if (!word.empty()) t.emplace(std::string(word), g.category);
                list = space == std::string_view::npos ? std::string_view{} : list.substr(space + 1);
            }
        }
        return t;
    }();
    return table;
}

}  // namespace

std::string_view extension_of(std::string_view name) {
    const auto dot = name.rfind('.');
    if (dot == std::string_view::npos || dot == 0 || dot + 1 == name.size()) return {};
    return name.substr(dot + 1);
}

std::string_view category_of(std::string_view lower_extension) {
    if (lower_extension.empty()) return category_names.back();
    const auto& t = lookup();
    const auto it = t.find(std::string(lower_extension));
    return it == t.end() ? std::string_view{"Other"} : it->second;
}

std::span<const std::string_view> categories() { return category_names; }

}  // namespace pc
