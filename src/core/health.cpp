#include "core/health.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <utility>

namespace pc {
namespace {

using nlohmann::json;

struct Explanation {
    std::string_view provider;
    std::int64_t code;
    std::string_view text;
};

constexpr Explanation explanations[] = {
    {"Application Error", 1000, "Windows recorded an application crash."},
    {"Application Hang", 1002, "An application stopped responding."},
    {"Windows Error Reporting", 1001, "Windows recorded an error report for an application or system problem."},
    {"Microsoft-Windows-WER-SystemErrorReporting", 1001, "Windows restarted after a stop error. See the reported stop code."},
    {"BugCheck", 1001, "Windows restarted after a stop error. See the reported stop code."},
    {"Microsoft-Windows-Kernel-Power", 41, "The previous session ended without a clean shutdown. This event records the restart."},
    {"Microsoft-Windows-Kernel-Power", 42, "Windows was entering sleep."},
    {"Microsoft-Windows-Kernel-Power", 107, "Windows resumed from sleep."},
    {"Microsoft-Windows-Power-Troubleshooter", 1, "Windows resumed and may have recorded what woke it."},
    {"EventLog", 6005, "The Windows Event Log service started."},
    {"EventLog", 6006, "The Windows Event Log service stopped cleanly."},
    {"EventLog", 6008, "Windows reported the previous shutdown was unexpected."},
    {"USER32", 1074, "A process or user requested a restart or shutdown."},
    {"Microsoft-Windows-Diagnostics-Performance", 100, "Windows recorded how long this startup took."},
    {"Microsoft-Windows-WindowsUpdateClient", 19, "Windows recorded a successful update installation."},
    {"Microsoft-Windows-WindowsUpdateClient", 20, "A Windows update failed to install. The error code can narrow down the cause."},
    {"Microsoft-Windows-WindowsUpdateClient", 21, "An installed update requested a restart."},
    {"Service Control Manager", 7000, "A Windows service failed to start."},
    {"Service Control Manager", 7001, "A service could not start because a dependency failed."},
    {"Service Control Manager", 7009, "Windows timed out waiting for a service to connect."},
    {"Service Control Manager", 7011, "A service did not respond within the allowed time."},
    {"Service Control Manager", 7023, "A service stopped and returned an error."},
    {"Service Control Manager", 7024, "A service stopped with a service-specific error."},
    {"Service Control Manager", 7031, "A service stopped unexpectedly. Windows recorded its recovery action."},
    {"Service Control Manager", 7034, "A service stopped unexpectedly."},
    {"Microsoft-Windows-Kernel-PnP", 219, "Windows reported a driver load problem for a device."},
    {"Microsoft-Windows-WHEA-Logger", 17, "Hardware reported a corrected error. Check repeated events for the same component."},
    {"Microsoft-Windows-WHEA-Logger", 18, "Hardware reported a fatal error. The event details identify the reporting component."},
    {"Microsoft-Windows-WHEA-Logger", 19, "Hardware reported a corrected error."},
    {"Disk", 7, "Windows reported a bad block on a storage device."},
    {"Disk", 51, "Windows hit a storage I/O error during a paging operation."},
    {"Disk", 153, "Windows retried a storage I/O operation."},
    {"Disk", 157, "Windows reported that a disk was removed unexpectedly."},
    {"Ntfs", 55, "Windows reported a problem with the NTFS file system structures."},
    {"Display", 4101, "The display driver stopped responding and Windows recovered it."},
};

bool same_provider(std::string_view a, std::string_view b) {
    return std::ranges::equal(a, b, [](unsigned char x, unsigned char y) {
        return std::tolower(x) == std::tolower(y);
    });
}

std::map<std::string, const json*> inventory_by_id(const json& inventory) {
    std::map<std::string, const json*> entries;
    for (const auto& item : inventory) {
        entries.emplace(item.at("id").get<std::string>(), &item);
    }
    return entries;
}

std::string markdown_text(std::string_view input) {
    std::string out;
    for (char character : input) {
        if (character == '\r' || character == '\n' || character == '\t') {
            character = ' ';
        }
        if (std::string_view(R"md(\*&_<>()[]!#{})md").find(character) != std::string_view::npos) {
            out += '\\';
        }
        out += character;
    }
    return out;
}

}  // namespace

std::string_view health_kind_label(std::string_view kind) {
    constexpr std::pair<std::string_view, std::string_view> labels[] = {
        {"error", "Windows errors"}, {"crash", "Application crashes"},
        {"blue_screen", "Windows stop errors"}, {"windows_update", "Windows updates"},
        {"app_change", "App changes"}, {"driver_change", "Driver changes"},
        {"boot", "Starts"}, {"boot_performance", "Boot timing"}, {"shutdown", "Shutdowns"},
        {"unexpected_shutdown", "Unexpected shutdowns"}, {"sleep", "Sleep"},
        {"wake", "Wake"}, {"memory_test", "Memory diagnostics"}, {"disk_check", "Disk checks"},
        {"usb", "USB activity"}, {"clock_sync", "Clock synchronization"}, {"bookmark", "Slowdown bookmarks"},
    };
    for (const auto& [key, label] : labels) {
        if (key == kind) {
            return label;
        }
    }
    return {};
}

std::string_view explain_health_event(std::string_view provider, std::int64_t code) {
    for (const auto& entry : explanations) {
        if (entry.code == code && same_provider(entry.provider, provider)) {
            return entry.text;
        }
    }
    return {};
}

std::vector<HealthEvent> inventory_changes(const json& before, const json& after,
                                           std::string_view kind, std::int64_t observed_at) {
    if (!before.is_array() || !after.is_array()) {
        return {};
    }
    const auto old = inventory_by_id(before);
    const auto current = inventory_by_id(after);
    std::vector<HealthEvent> changes;
    const auto record = [&](const std::string& id, const json& item, std::string_view operation,
                            const std::string& previous) {
        const auto version = item.value("version", std::string{});
        const auto name = item.value("name", id);
        changes.push_back({observed_at, std::to_string(observed_at) + "/" + id, std::string(kind),
                           kind == "driver_change" ? "Device inventory" : "Installed apps",
                           std::nullopt, name, {},
                           {{"operation", operation}, {"version", version}, {"old_version", previous},
                            {"observed", true}}});
    };

    for (const auto& [id, item] : current) {
        const auto older = old.find(id);
        if (older == old.end()) {
            record(id, *item, kind == "driver_change" ? "device_seen" : "added", "");
        } else {
            const auto previous = older->second->value("version", std::string{});
            const auto version = item->value("version", std::string{});
            if (!previous.empty() && !version.empty() &&
                (version != previous || item->value("driver", std::string{}) !=
                                        older->second->value("driver", std::string{}))) {
                record(id, *item, "changed", previous);
            }
        }
    }
    for (const auto& [id, item] : old) {
        if (kind != "driver_change" && !current.contains(id)) {
            record(id, *item, "removed", item->value("version", std::string{}));
        }
    }
    return changes;
}

std::string health_report(const json& counts, const std::vector<HealthRecord>& records,
                          bool include_private) {
    std::string report = "# Panopticontrol health report\n\n## Recorded activity\n\n";
    for (auto it = counts.begin(); it != counts.end(); ++it) {
        const auto label = health_kind_label(it.key());
        if (!label.empty() && it->is_number_integer()) {
            report += "- " + std::string(label) + " — " + it->dump() + '\n';
        }
    }
    if (records.empty()) {
        return report;
    }
    report += "\n## Recent records\n\n";
    for (const auto& record : records) {
        const auto& event = record.event;
        const auto label = health_kind_label(event.kind);
        if (label.empty()) {
            continue;
        }
        report += "- " + std::string(label);
        if (event.code) {
            report += " (code " + std::to_string(*event.code) + ')';
        }
        if (include_private && !event.title.empty()) {
            report += " — " + markdown_text(event.title);
        }
        if (include_private && !event.detail.empty()) {
            report += " — " + markdown_text(event.detail);
        }
        report += '\n';
    }
    return report;
}

}  // namespace pc
