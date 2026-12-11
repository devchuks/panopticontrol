#include "core/srum_energy.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <map>
#include <unordered_map>
#include <vector>

namespace pc {
namespace {

using nlohmann::json;

std::string_view trim(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) text.remove_suffix(1);
    return text;
}

std::vector<std::string_view> split(std::string_view line) {
    std::vector<std::string_view> fields;
    while (true) {
        const auto comma = line.find(',');
        fields.push_back(trim(line.substr(0, comma)));
        if (comma == std::string_view::npos) return fields;
        line.remove_prefix(comma + 1);
    }
}

template <typename T>
std::optional<T> number(std::string_view text) {
    T value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size()) return {};
    return value;
}

// Days since 1970-01-01 for a proleptic Gregorian date (Howard Hinnant's algorithm).
std::int64_t days_from_civil(std::int64_t year, unsigned month, unsigned day) {
    year -= month <= 2;
    const auto era = (year >= 0 ? year : year - 399) / 400;
    const auto year_of_era = static_cast<unsigned>(year - era * 400);
    const auto day_of_year = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    const auto day_of_era = year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
    return era * 146097 + static_cast<std::int64_t>(day_of_era) - 719468;
}

// "C:\...\Program.exe" becomes "Program.exe"; packaged app IDs stay as they are.
std::string app_label(std::string_view id) {
    const auto slash = id.find_last_of("\\/");
    if (slash != std::string_view::npos) id.remove_prefix(slash + 1);
    if (id.size() > 128) id = id.substr(0, 128);
    std::string label;
    for (const char c : id) label += (static_cast<unsigned char>(c) < 0x20) ? '?' : c;
    return label.empty() ? "Unknown" : label;
}

double share(double part, double whole) {
    return whole > 0 ? std::round(part / whole * 1000.0) / 10.0 : 0.0;
}

struct Day {
    double total = 0;  // every owner: the user's apps, Windows services and other accounts
    double user = 0;
    std::unordered_map<std::string, double> apps;
};

}  // namespace

std::optional<std::int64_t> parse_srum_time(std::string_view text) {
    // YYYY-MM-DDTHH:MM:SS with an optional fraction, which is ignored.
    if (text.size() < 19 || text[4] != '-' || text[7] != '-' || text[10] != 'T' || text[13] != ':' ||
        text[16] != ':') return {};
    const auto year = number<int>(text.substr(0, 4)), month = number<int>(text.substr(5, 2)),
               day = number<int>(text.substr(8, 2)), hour = number<int>(text.substr(11, 2)),
               minute = number<int>(text.substr(14, 2)), second = number<int>(text.substr(17, 2));
    if (!year || !month || !day || !hour || !minute || !second || *year < 1970 || *month < 1 || *month > 12 ||
        *day < 1 || *day > 31 || *hour > 23 || *minute > 59 || *second > 60) return {};
    return days_from_civil(*year, static_cast<unsigned>(*month), static_cast<unsigned>(*day)) * 86400 +
           *hour * 3600 + *minute * 60 + *second;
}

json summarize_srum_energy(std::istream& csv, const SrumEnergyOptions& options) {
    std::string line;
    if (!std::getline(csv, line) || line.size() > srum_energy_max_line) return {{"state", "unsupported_format"}};
    if (line.starts_with("\xEF\xBB\xBF")) line.erase(0, 3);
    const auto header = split(line);
    auto column = [&](std::string_view name) -> std::optional<std::size_t> {
        const auto found = std::find(header.begin(), header.end(), name);
        return found == header.end() ? std::nullopt : std::optional(static_cast<std::size_t>(found - header.begin()));
    };
    const auto app = column("AppId"), user = column("UserId"), stamp = column("TimeStamp"),
               battery = column("OnBattery"), energy = column("TotalEnergyConsumption");
    if (!app || !user || !stamp || !battery || !energy) return {{"state", "unsupported_format"}};
    const auto needed = (std::max)({*app, *user, *stamp, *battery, *energy});

    const auto first_day = options.calendar(options.now - static_cast<std::int64_t>(options.days - 1) * 86400).key;
    std::map<int, Day> days;
    std::size_t rows = 0;
    bool partial = false;
    while (std::getline(csv, line)) {
        if (++rows > srum_energy_max_rows) { partial = true; break; }
        if (line.size() > srum_energy_max_line) { partial = true; continue; }
        if (trim(line).empty()) continue;
        const auto fields = split(line);
        if (fields.size() <= needed) { partial = true; continue; }
        if (fields[*battery] != "TRUE") continue;
        const auto at = parse_srum_time(fields[*stamp]);
        const auto used = number<double>(fields[*energy]);
        if (!at || !used || !std::isfinite(*used) || *used < 0) { partial = true; continue; }
        if (*at > options.now + 60) continue;
        const auto key = options.calendar(*at).key;
        if (key < first_day) continue;
        auto& totals = days[key];
        totals.total += *used;
        if (fields[*user] != options.user_sid) continue;
        totals.user += *used;
        auto label = app_label(fields[*app]);
        if (totals.apps.size() >= 2048 && !totals.apps.contains(label)) {
            partial = true;  // keeps memory bounded on a strange export; its energy stays in "other apps"
            continue;
        }
        totals.apps[std::move(label)] += *used;
    }

    json result = json::array();
    for (auto day = days.rbegin(); day != days.rend(); ++day) {
        std::vector<std::pair<std::string, double>> apps(day->second.apps.begin(), day->second.apps.end());
        std::sort(apps.begin(), apps.end(), [](const auto& a, const auto& b) {
            return a.second != b.second ? a.second > b.second : a.first < b.first;
        });
        json listed = json::array();
        double shown = 0;
        for (const auto& [name, used] : apps) {
            if (listed.size() == options.apps_per_day || used <= 0) break;
            listed.push_back({{"name", name}, {"share_percent", share(used, day->second.total)}});
            shown += used;
        }
        result.push_back({{"day", day->first},
                          {"apps", std::move(listed)},
                          {"other_apps_share_percent", share(day->second.user - shown, day->second.total)},
                          {"windows_and_other_accounts_share_percent",
                           share(day->second.total - day->second.user, day->second.total)}});
    }
    return {{"state", days.empty() ? "no_battery_data" : "ok"},
            {"unit", "share_of_on_battery_energy"},
            {"days", std::move(result)},
            {"partial", partial}};
}

}  // namespace pc
