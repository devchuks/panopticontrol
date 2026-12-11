#include "core/winget_list.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <vector>

namespace pc {
namespace {

std::string without_terminal_codes(std::string_view output) {
    std::string text;
    text.reserve(output.size());
    for (std::size_t i = 0; i < output.size(); ++i) {
        if (output[i] == '\x1b' && i + 1 < output.size() && output[i + 1] == '[') {
            i += 2;
            while (i < output.size() && (output[i] < '@' || output[i] > '~')) {
                ++i;
            }
        } else if (output[i] != '\b') {
            text += output[i];
        }
    }
    return text;
}

std::string_view trim(std::string_view s) {
    const auto start = s.find_first_not_of(" \t\r");
    return start == s.npos ? std::string_view{} : s.substr(start, s.find_last_not_of(" \t\r") - start + 1);
}

std::vector<std::string_view> cells(std::string_view row) {
    std::vector<std::string_view> values;
    row = trim(row);
    while (!row.empty() && values.size() <= 12) {
        const auto gap = row.find("  ");
        values.push_back(trim(row.substr(0, gap)));
        row = gap == row.npos ? std::string_view{} : trim(row.substr(gap + 2));
    }
    return values;
}

bool package_id(std::string_view id) {
    return !id.empty() && id.size() <= 180 && std::ranges::all_of(id, [](unsigned char c) {
        return std::isalnum(c) || c == '.' || c == '-' || c == '_';
    });
}

bool separator(std::string_view line) {
    return line.size() >= 8 && line.find_first_not_of('-') == line.npos;
}

}  // namespace

HealthBatch read_winget_list(std::string_view output, std::uint32_t exit_code, std::int64_t now) {
    HealthBatch batch{"winget", "unavailable", now, std::nullopt, std::nullopt, {}};
    if (output.size() > health_snapshot_bytes) {
        return batch;
    }
    const auto text = without_terminal_codes(output);
    if (exit_code != 0 && exit_code != 0x8a15002b) {
        return batch;
    }
    constexpr std::array<std::string_view, 5> headings{"Name", "Id", "Version", "Available", "Source"};
    auto remaining = std::string_view(text);
    bool header = false;
    bool in_rows = false;
    bool partial = false;
    auto rows = nlohmann::json::array();
    while (!remaining.empty()) {
        const auto end = remaining.find_first_of("\r\n");
        const auto line = trim(remaining.substr(0, end));
        remaining = end == remaining.npos ? std::string_view{} : remaining.substr(end + 1);
        if (line.empty()) {
            continue;
        }
        const auto values = cells(line);
        if (!in_rows) {
            if (header && separator(line)) {
                in_rows = true;
            } else {
                header = std::ranges::equal(values, headings);
            }
            continue;
        }
        if (line.ends_with("upgrades available.") || line.ends_with("upgrade available.")) {
            continue;
        }
        if (values.size() < 5 || !package_id(values[values.size() - 4])) {
            partial = true;
            continue;
        }
        if (rows.size() == 256) {
            partial = true;
            break;
        }
        const std::size_t id = values.size() - 4;
        const auto name = trim(line.substr(0, static_cast<std::size_t>(values[id].data() - line.data())));
        if (name.size() > 320 || values[id + 1].size() > 80 || values[id + 2].size() > 80 ||
            values[id + 3].size() > 120) {
            partial = true;
            continue;
        }
        rows.push_back({{"name", name}, {"id", values[id]}, {"version", values[id + 1]},
                        {"available", values[id + 2]}, {"source", values[id + 3]}});
    }

    if ((!in_rows || rows.empty()) &&
        (text.find("No applicable upgrade found") != text.npos ||
         text.find("No applicable update found") != text.npos ||
         text.find("No installed package found matching input criteria") != text.npos)) {
        batch.state = "empty";
        batch.data = nlohmann::json::array();
    } else if (exit_code == 0 && in_rows && !rows.empty()) {
        batch.state = partial ? "partial" : "ready";
        batch.data = std::move(rows);
    }
    return batch;
}

}  // namespace pc
