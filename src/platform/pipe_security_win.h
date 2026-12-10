#pragma once

#ifdef _WIN32

// Who may open the service's pipe, and checking who actually did.
//
// Layer 1, the pipe's security descriptor (checked by Windows at CreateFile):
//   D:P              protected DACL, nothing inherited
//   (D;;GA;;;NU)     deny anyone logged on over the network
//   (A;;GA;;;SY)     allow SYSTEM (the service account from batch 10)
//   (A;;GA;;;<user>) allow this user's account, nobody else (no Administrators, no Everyone)
//   S:(ML;;NW;;;ME)  mandatory label Medium, no-write-up: Low-integrity (sandboxed) processes
//                    running as this user can't write to it, even though the DACL allows the user.
// Layer 2, PIPE_REJECT_REMOTE_CLIENTS on the pipe itself.
// Layer 3, after the first message the server impersonates the client and checks its token.

#include "platform/unique_handle.h"

#include <memory>
#include <string>

namespace pc::platform {

struct LocalFreeDeleter {
    void operator()(void* p) const noexcept { LocalFree(p); }
};
using UniqueSecurityDescriptor = std::unique_ptr<void, LocalFreeDeleter>;

// This process's user SID as "S-1-5-21-...". Empty on failure.
std::wstring current_user_sid();

// The SDDL string above for `user_sid`.
std::wstring pipe_sddl(const std::wstring& user_sid);

// Builds the descriptor. Null on failure.
UniqueSecurityDescriptor make_pipe_security(const std::wstring& user_sid);

// Impersonates the client of `pipe` (which must have sent at least one message), reads its
// token and returns true if it is `user_sid`, enabled (not deny-only) and at least Medium
// integrity. Otherwise false, with the reason in `why`.
bool pipe_client_allowed(HANDLE pipe, const std::wstring& user_sid, std::string& why);

}  // namespace pc::platform

#endif  // _WIN32
