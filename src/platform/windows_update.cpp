#include "platform/windows_update.h"

#include "platform/windows_health_probe.h"

#include <oleauto.h>
#include <wuapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <memory>

namespace pc::platform {
namespace {

using Microsoft::WRL::ComPtr;
using nlohmann::json;

std::string take_bstr(BSTR value) {
    const std::unique_ptr<wchar_t, decltype(&SysFreeString)> owner(value, &SysFreeString);
    return value ? health_utf8(std::wstring_view(value, SysStringLen(value))) : "";
}

std::int64_t update_time(DATE value) {
    SYSTEMTIME date{};
    FILETIME time{};
    if (!VariantTimeToSystemTime(value, &date) || !SystemTimeToFileTime(&date, &time)) {
        return 0;
    }
    return health_unix_seconds(time);
}

std::string identity(IUpdateIdentity* update) {
    BSTR raw = nullptr;
    update->get_UpdateID(&raw);
    auto id = take_bstr(raw);
    LONG revision = 0;
    update->get_RevisionNumber(&revision);
    return id.empty() ? id : id + '/' + std::to_string(revision);
}

json history_categories(IUpdateHistoryEntry* item) {
    auto names = json::array();
    ComPtr<IUpdateHistoryEntry2> extended;
    ComPtr<ICategoryCollection> categories;
    LONG count = 0;
    if (FAILED(item->QueryInterface(IID_PPV_ARGS(extended.GetAddressOf()))) ||
        FAILED(extended->get_Categories(categories.GetAddressOf())) || !categories ||
        FAILED(categories->get_Count(&count))) {
        return names;
    }
    for (LONG i = 0; i < std::min(count, 12L); ++i) {
        ComPtr<ICategory> category;
        if (SUCCEEDED(categories->get_Item(i, category.GetAddressOf())) && category) {
            BSTR raw_name = nullptr;
            BSTR raw_id = nullptr;
            category->get_Name(&raw_name);
            category->get_CategoryID(&raw_id);
            names.push_back({{"id", take_bstr(raw_id)}, {"name", take_bstr(raw_name)}});
        }
    }
    return names;
}

void read_history(IUpdateSearcher& searcher, HealthBatch& out) {
    LONG available = 0;
    const HRESULT count_result = searcher.GetTotalHistoryCount(&available);
    if (FAILED(count_result)) {
        out.state = health_win_status(count_result);
        return;
    }
    if (available <= 0) {
        out.state = "empty";
        return;
    }
    const LONG total = std::min(available, static_cast<LONG>(health_batch_limit));
    for (LONG offset = 0; offset < total; offset += 64) {
        ComPtr<IUpdateHistoryEntryCollection> history;
        const HRESULT result = searcher.QueryHistory(offset, std::min(64L, total - offset), history.GetAddressOf());
        if (FAILED(result) || !history) {
            out.state = out.events.empty() ? health_win_status(result) : "partial";
            return;
        }
        LONG count = 0;
        if (FAILED(history->get_Count(&count))) {
            out.state = out.events.empty() ? "unavailable" : "partial";
            return;
        }
        for (LONG i = 0; i < count && out.events.size() < health_batch_limit; ++i) {
            ComPtr<IUpdateHistoryEntry> item;
            ComPtr<IUpdateIdentity> update;
            DATE date = 0;
            if (FAILED(history->get_Item(i, item.GetAddressOf())) || !item ||
                FAILED(item->get_Date(&date)) ||
                FAILED(item->get_UpdateIdentity(update.GetAddressOf())) || !update) {
                out.state = "partial";
                continue;
            }
            const auto at = update_time(date);
            if (at < out.checked_at - health_retention_seconds) {
                return;
            }
            auto id = identity(update.Get());
            if (at <= 0 || id.empty()) {
                out.state = "partial";
                continue;
            }
            BSTR raw_title = nullptr;
            item->get_Title(&raw_title);
            const auto title = take_bstr(raw_title);
            OperationResultCode outcome = orcNotStarted;
            UpdateOperation operation = uoInstallation;
            LONG error = 0;
            item->get_ResultCode(&outcome);
            item->get_Operation(&operation);
            item->get_HResult(&error);
            const auto categories = history_categories(item.Get());
            const auto is_driver = std::ranges::any_of(categories, [](const json& category) {
                return category.value("name", "") == "Drivers";
            });
            const char* outcome_text = outcome == orcSucceeded ? "succeeded" :
                                       outcome == orcSucceededWithErrors ? "succeeded_with_errors" :
                                       outcome == orcFailed ? "failed" :
                                       outcome == orcAborted ? "aborted" : "unknown";
            const char* operation_text = operation == uoUninstallation ? "uninstall" : "install";
            id += '/' + std::to_string(date) + '/' + operation_text + '/' + std::to_string(error);
            out.events.push_back({at, id, "windows_update", "Windows Update Agent", error, title, {},
                                  {{"operation", operation_text}, {"result", outcome_text},
                                   {"driver", is_driver}, {"categories", categories}}});
        }
    }
    if (total < available) {
        out.state = "partial";
    }
}

void read_pending(IUpdateSearcher& searcher, HealthBatch& out) {
    BSTR raw = SysAllocString(L"IsInstalled=0 and IsHidden=0");
    const std::unique_ptr<wchar_t, decltype(&SysFreeString)> criteria(raw, &SysFreeString);
    ComPtr<ISearchResult> search;
    const HRESULT result = raw ? searcher.Search(raw, search.GetAddressOf()) : E_OUTOFMEMORY;
    if (FAILED(result) || !search) {
        out.state = health_win_status(result);
        return;
    }
    OperationResultCode operation = orcNotStarted;
    ComPtr<IUpdateCollection> updates;
    LONG count = 0;
    if (FAILED(search->get_ResultCode(&operation)) ||
        (operation != orcSucceeded && operation != orcSucceededWithErrors) ||
        FAILED(search->get_Updates(updates.GetAddressOf())) || !updates ||
        FAILED(updates->get_Count(&count))) {
        out.state = "unavailable";
        return;
    }
    out.state = count == 0 ? "empty" : (count > 240 || operation == orcSucceededWithErrors ? "partial" : "ready");
    auto rows = json::array();
    for (LONG i = 0; i < std::min(count, 240L); ++i) {
        ComPtr<IUpdate> item;
        ComPtr<IUpdateIdentity> update;
        if (FAILED(updates->get_Item(i, item.GetAddressOf())) || !item ||
            FAILED(item->get_Identity(update.GetAddressOf())) || !update) {
            out.state = "partial";
            continue;
        }
        const auto id = identity(update.Get());
        BSTR raw_title = nullptr;
        item->get_Title(&raw_title);
        auto title = take_bstr(raw_title);
        if (title.size() > 1024 || id.empty()) {
            out.state = "partial";
            continue;
        }
        VARIANT_BOOL downloaded = VARIANT_FALSE;
        UpdateType type = utSoftware;
        const HRESULT downloaded_result = item->get_IsDownloaded(&downloaded);
        item->get_Type(&type);
        rows.push_back({{"id", id}, {"title", std::move(title)}, {"driver", type == utDriver},
                        {"downloaded", SUCCEEDED(downloaded_result) ? json(downloaded != VARIANT_FALSE) : json(nullptr)}});
    }
    out.data = std::move(rows);
}

}  // namespace

HealthBatch collect_windows_update(std::string_view source, std::int64_t now) {
    HealthBatch out{std::string(source), "ready", now, std::nullopt, std::nullopt, {}};
    ComPtr<IUpdateSession> session;
    auto result = CoCreateInstance(__uuidof(UpdateSession), nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(session.GetAddressOf()));
    if (FAILED(result)) {
        out.state = health_win_status(result);
        return out;
    }
    ComPtr<IUpdateSearcher> searcher;
    result = session->CreateUpdateSearcher(searcher.GetAddressOf());
    if (SUCCEEDED(result)) {
        result = searcher->put_Online(VARIANT_FALSE);
    }
    if (SUCCEEDED(result)) {
        result = searcher->put_CanAutomaticallyUpgradeService(VARIANT_FALSE);
    }
    if (FAILED(result)) {
        out.state = health_win_status(result);
        return out;
    }
    if (source == "windows_update_history") {
        read_history(*searcher.Get(), out);
    } else {
        read_pending(*searcher.Get(), out);
    }
    return out;
}

}  // namespace pc::platform
