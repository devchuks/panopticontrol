#include "platform/pipe_security_win.h"

#include <cstdlib>
#include <vector>

#include <sddl.h>

namespace pc::platform {

namespace {

std::vector<unsigned char> token_info(HANDLE token, TOKEN_INFORMATION_CLASS cls) {
    DWORD size = 0;
    GetTokenInformation(token, cls, nullptr, 0, &size);
    if (size == 0) {
        return {};
    }
    std::vector<unsigned char> buf(size);
    if (!GetTokenInformation(token, cls, buf.data(), size, &size)) {
        return {};
    }
    return buf;
}

std::wstring sid_string(PSID sid) {
    wchar_t* text = nullptr;
    if (!ConvertSidToStringSidW(sid, &text)) {
        return {};
    }
    std::wstring out(text);
    LocalFree(text);
    return out;
}

// Restores the thread's own identity when it goes out of scope, even on an early return.
// If that ever fails the thread would keep running as the client, so the process stops instead.
struct RevertOnExit {
    ~RevertOnExit() {
        if (!RevertToSelf()) {
            std::abort();
        }
    }
};

}  // namespace

std::wstring current_user_sid() {
    HANDLE raw = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) {
        return {};
    }
    UniqueHandle token(raw);
    const auto buf = token_info(token.get(), TokenUser);
    if (buf.empty()) {
        return {};
    }
    return sid_string(reinterpret_cast<const TOKEN_USER*>(buf.data())->User.Sid);
}

std::wstring pipe_sddl(const std::wstring& user_sid) {
    return L"D:P(D;;GA;;;NU)(A;;GA;;;SY)(A;;GA;;;" + user_sid + L")S:(ML;;NW;;;ME)";
}

UniqueSecurityDescriptor make_pipe_security(const std::wstring& user_sid) {
    if (user_sid.empty()) {
        return nullptr;
    }
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(pipe_sddl(user_sid).c_str(), SDDL_REVISION_1,
                                                              &sd, nullptr)) {
        return nullptr;
    }
    return UniqueSecurityDescriptor(sd);
}

bool pipe_client_allowed(HANDLE pipe, const std::wstring& user_sid, std::string& why) {
    if (!ImpersonateNamedPipeClient(pipe)) {
        why = "could not impersonate the client (error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    HANDLE raw = nullptr;
    BOOL opened = FALSE;
    {
        RevertOnExit revert;
        // OpenAsSelf = TRUE: open the token with our own rights, not the client's.
        opened = OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &raw);
    }
    if (!opened) {
        // Anonymous clients have no token to read: refuse them.
        why = "could not read the client's identity (error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    UniqueHandle token(raw);

    const auto user = token_info(token.get(), TokenUser);
    if (user.empty()) {
        why = "could not read the client's user";
        return false;
    }
    const auto* tu = reinterpret_cast<const TOKEN_USER*>(user.data());
    if (sid_string(tu->User.Sid) != user_sid) {
        why = "client runs as a different user";
        return false;
    }
    if (tu->User.Attributes & SE_GROUP_USE_FOR_DENY_ONLY) {
        why = "client's user is deny-only (restricted token)";
        return false;
    }

    const auto label = token_info(token.get(), TokenIntegrityLevel);
    if (label.empty()) {
        why = "could not read the client's integrity level";
        return false;
    }
    const auto* tml = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(label.data());
    const DWORD count = *GetSidSubAuthorityCount(tml->Label.Sid);
    const DWORD level = *GetSidSubAuthority(tml->Label.Sid, count - 1);
    if (level < SECURITY_MANDATORY_MEDIUM_RID) {
        why = "client is below Medium integrity";
        return false;
    }
    return true;
}

}  // namespace pc::platform
