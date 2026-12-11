#include "platform/sensor_helper_win.h"

#include <array>
#include <filesystem>
#include <memory>
#include <utility>

namespace pc::platform {
namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr auto max_reply = 48 * 1024u;
constexpr auto memory_limit = 80ull * 1024 * 1024;
constexpr auto reply_timeout = 8s;
constexpr auto retry_delay = 60s;

struct ProcessAttributes {
    LPPROC_THREAD_ATTRIBUTE_LIST list = nullptr;
    ~ProcessAttributes() { if (list) DeleteProcThreadAttributeList(list); }
};

std::filesystem::path helper_path() {
    std::wstring path(32768, L'\0');
    const DWORD chars = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (chars == 0 || chars >= path.size()) return {};
    path.resize(chars);
    return std::filesystem::path(path).parent_path() / "sensors" / "panopticontrol-sensors.exe";
}

bool make_pipe(UniqueHandle& reader, UniqueHandle& writer, bool child_reads) {
    SECURITY_ATTRIBUTES inheritable{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE read = nullptr, write = nullptr;
    if (!CreatePipe(&read, &write, &inheritable, max_reply)) return false;
    reader.reset(read);
    writer.reset(write);
    return SetHandleInformation(child_reads ? write : read, HANDLE_FLAG_INHERIT, 0) != FALSE;
}

}  // namespace

std::optional<nlohmann::json> parse_sensor_sample(std::string_view text) {
    using nlohmann::json;
    if (text.size() > max_reply) return {};
    auto sample = json::parse(text, nullptr, false);
    if (!sample.is_object()) return {};
    const auto timestamp = sample.find("sampled_at");
    const auto library = sample.find("library_available");
    const auto readings = sample.find("readings");
    const auto clocks = sample.find("nvidia_clock_events");
    const auto power_mode = sample.find("lenovo_power_mode");
    const auto cpu_driver = sample.find("cpu_driver");
    if (timestamp == sample.end() || !timestamp->is_number_integer() ||
        library == sample.end() || !library->is_boolean() ||
        readings == sample.end() || !readings->is_array() || readings->size() > 128 ||
        clocks == sample.end() || !(clocks->is_null() || (clocks->is_array() && clocks->size() <= 32)) ||
        power_mode == sample.end() || !(power_mode->is_string() || power_mode->is_null())) return {};
    // Optional so an older helper still works; when present it is one of three known states.
    if (cpu_driver != sample.end() && !(cpu_driver->is_null() || *cpu_driver == "not_installed" ||
        *cpu_driver == "needs_admin" || *cpu_driver == "ready")) return {};
    // Lenovo fan source, also optional: null until the helper's first fan read finishes.
    const auto fan_state = sample.find("fan_state");
    if (fan_state != sample.end() && !(fan_state->is_null() || *fan_state == "ready" ||
        *fan_state == "access_denied" || *fan_state == "unavailable")) return {};
    for (const auto& reading : *readings) {
        if (!reading.is_object()) return {};
        for (const auto* field : {"id", "device_id", "device_kind", "device_name", "name", "unit"}) {
            const auto value = reading.find(field);
            if (value == reading.end() || !value->is_string()) return {};
        }
        const auto value = reading.find("value");
        if (value == reading.end() || !value->is_number()) return {};
    }
    return sample;
}

SensorHelper::~SensorHelper() {
    stop();
}

bool SensorHelper::start() {
    const auto path = helper_path();
    std::error_code error;
    if (path.empty() || !std::filesystem::is_regular_file(path, error)) return false;

    UniqueHandle job(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE |
        JOB_OBJECT_LIMIT_PROCESS_MEMORY | JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
    limits.BasicLimitInformation.ActiveProcessLimit = 1;
    limits.ProcessMemoryLimit = memory_limit;
    if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation,
                                         &limits, sizeof(limits))) return false;

    UniqueHandle child_in, parent_in, parent_out, child_out;
    if (!make_pipe(child_in, parent_in, true) || !make_pipe(parent_out, child_out, false)) return false;

    SECURITY_ATTRIBUTES inheritable{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    UniqueHandle child_err(CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                      &inheritable, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!child_err) return false;
    std::array<HANDLE, 3> handles{child_in.get(), child_out.get(), child_err.get()};
    SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
    if (bytes == 0) return false;
    const auto storage = std::make_unique<std::byte[]>(bytes);
    auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.get());
    if (!InitializeProcThreadAttributeList(list, 1, 0, &bytes)) return false;
    const ProcessAttributes attributes{list};
    if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles.data(),
                                   sizeof(handles), nullptr, nullptr)) return false;

    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = child_in.get();
    startup.StartupInfo.hStdOutput = child_out.get();
    startup.StartupInfo.hStdError = child_err.get();
    startup.lpAttributeList = list;
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(path.c_str(), nullptr, nullptr, nullptr, TRUE,
                        CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT,
                        nullptr, path.parent_path().c_str(), &startup.StartupInfo, &info)) return false;
    UniqueHandle process(info.hProcess), thread(info.hThread);
    if (!AssignProcessToJobObject(job.get(), process.get()) || ResumeThread(thread.get()) == DWORD(-1)) {
        // This is the child we just created, still suspended on this path.
        TerminateProcess(process.get(), 1);
        return false;
    }
    job_ = std::move(job);
    process_ = std::move(process);
    input_ = std::move(parent_in);
    output_ = std::move(parent_out);
    return true;
}

void SensorHelper::stop() {
    input_.reset();  // Tell the helper to exit normally.
    if (process_) WaitForSingleObject(process_.get(), 200);
    job_.reset();    // Also stops a stuck child and covers parent crashes.
    output_.reset();
    process_.reset();
    sent_at_.reset();
    response_.clear();
    latest_.reset();
}

bool SensorHelper::receive() {
    DWORD available = 0;
    if (!PeekNamedPipe(output_.get(), nullptr, 0, nullptr, &available, nullptr) ||
        available > max_reply - response_.size()) return false;
    if (available == 0) return true;

    const auto start = response_.size();
    response_.resize(start + available);
    DWORD bytes = 0;
    if (!ReadFile(output_.get(), response_.data() + start, available, &bytes, nullptr) || bytes != available) {
        return false;
    }
    const auto line_end = response_.find('\n');
    if (line_end == std::string::npos) return response_.size() < max_reply;
    if (line_end + 1 != response_.size()) return false;
    latest_ = parse_sensor_sample(std::string_view(response_).substr(0, line_end));
    response_.clear();
    sent_at_.reset();
    return latest_.has_value();
}

const std::optional<nlohmann::json>& SensorHelper::poll() {
    const auto now = Clock::now();
    if (!process_ && (now < retry_at_ || !start())) {
        if (now >= retry_at_) retry_at_ = now + retry_delay;
        return latest_;
    }
    bool ok = WaitForSingleObject(process_.get(), 0) == WAIT_TIMEOUT;
    if (ok && sent_at_) {
        ok = receive() && (!sent_at_ || now - *sent_at_ < reply_timeout);
    }
    if (ok && !sent_at_) {
        DWORD bytes = 0;
        ok = WriteFile(input_.get(), "s", 1, &bytes, nullptr) && bytes == 1;
        sent_at_ = now;
    }
    if (!ok) {
        stop();
        retry_at_ = now + retry_delay;
    }
    return latest_;
}

}  // namespace pc::platform
