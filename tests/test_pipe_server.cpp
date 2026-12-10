// The real pipe, end to end, including who may and may not connect.
// Each test uses its own pipe name, so nothing here touches a running Panopticontrol.

#include "ipc/hub.h"
#include "platform/pipe_client_win.h"
#include "platform/pipe_security_win.h"
#include "platform/pipe_server_win.h"

#include <gtest/gtest.h>

#include <atomic>
#include <mutex>
#include <thread>
#include <vector>

#include <sddl.h>

namespace {

using namespace pc;
using namespace std::chrono_literals;
using nlohmann::json;

std::wstring test_pipe_name() {
    const auto* info = testing::UnitTest::GetInstance()->current_test_info();
    const std::string name = std::string("Panopticontrol.Test.") + info->name() + "." +
                             std::to_string(GetCurrentProcessId());
    return L"\\\\.\\pipe\\" + std::wstring(name.begin(), name.end());
}

struct PipeTest : testing::Test {
    ipc::Hub hub{{"readings"}, {"echo"}, [](const std::string&, const json& p) { return p; }};
    std::mutex log_mutex;
    std::vector<std::string> log_lines;
    platform::PipeServerConfig config{test_pipe_name(), 2, 1000ms};
    std::unique_ptr<platform::PipeServer> server;

    void SetUp() override {
        server = std::make_unique<platform::PipeServer>(hub, config, [this](const std::string& line) {
            std::lock_guard lock(log_mutex);
            log_lines.push_back(line);
        });
        std::string error;
        ASSERT_TRUE(server->start(error)) << error;
    }

    bool logged(const std::string& part) {
        std::lock_guard lock(log_mutex);
        for (const auto& l : log_lines) {
            if (l.find(part) != std::string::npos) {
                return true;
            }
        }
        return false;
    }

    platform::PipeClient connect() {
        DWORD error = 0;
        auto c = platform::PipeClient::connect(config.name, error);
        if (!c) {
            ADD_FAILURE() << "connect failed, Windows error " << error;
            std::abort();  // the rest of the test can't run
        }
        return std::move(*c);
    }

    static json receive(platform::PipeClient& c) {
        auto m = c.receive(3s);
        return m ? json::parse(*m) : json();
    }

    static void hello(platform::PipeClient& c) {
        ASSERT_TRUE(c.send(R"({"type":"hello","version":1})"));
        ASSERT_EQ(receive(c)["type"], "welcome");
    }
};

// Runs `body` on a fresh thread that impersonates `token`, as a stand-in for "another account"
// without creating one.
template <class F>
void as_token(HANDLE primary, F body) {
    HANDLE imp = nullptr;
    ASSERT_TRUE(DuplicateTokenEx(primary, TOKEN_ALL_ACCESS, nullptr, SecurityImpersonation, TokenImpersonation, &imp));
    platform::UniqueHandle impersonation(imp);
    std::thread t([&] {
        ASSERT_TRUE(SetThreadToken(nullptr, impersonation.get()));
        body();
        RevertToSelf();
    });
    t.join();
}

platform::UniqueHandle own_token() {
    HANDLE t = nullptr;
    EXPECT_TRUE(OpenProcessToken(GetCurrentProcess(), TOKEN_ALL_ACCESS, &t));
    return platform::UniqueHandle(t);
}

TEST_F(PipeTest, HelloSubscribeAndReceiveEvents) {
    auto c = connect();
    hello(c);
    ASSERT_TRUE(c.send(R"({"type":"subscribe","topics":["readings"]})"));
    // Wait until the server has processed the subscription.
    for (int i = 0; i < 100 && !hub.has_subscribers("readings"); ++i) {
        std::this_thread::sleep_for(10ms);
    }
    hub.publish("readings", {{"cpu_percent", 4.5}});
    const json ev = receive(c);
    EXPECT_EQ(ev["topic"], "readings");
    EXPECT_EQ(ev["data"]["cpu_percent"], 4.5);

    ASSERT_TRUE(c.send(R"({"type":"request","id":3,"method":"echo","params":{"a":1}})"));
    const json r = receive(c);
    EXPECT_EQ(r["id"], 3);
    EXPECT_EQ(r["data"]["a"], 1);
}

TEST_F(PipeTest, ClientCanCheckTheServerProgram) {
    auto c = connect();
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    EXPECT_EQ(_wcsicmp(c.server_program().c_str(), self), 0);
}

TEST_F(PipeTest, BadFirstMessageGetsErrorThenHangUp) {
    auto c = connect();
    ASSERT_TRUE(c.send(R"({"type":"subscribe","topics":["readings"]})"));
    EXPECT_EQ(receive(c)["error"]["code"], "hello_required");
    EXPECT_FALSE(c.receive(2s));
    EXPECT_TRUE(c.closed());
}

TEST_F(PipeTest, OversizedFrameIsDisconnected) {
    auto c = connect();
    hello(c);
    const char huge[4] = {'\x01', '\x00', '\x10', '\x00'};  // announces ~1 MiB + 1
    DWORD n = 0;
    WriteFile(c.handle(), huge, 4, &n, nullptr);
    EXPECT_FALSE(c.receive(2s));
    EXPECT_TRUE(c.closed());
    EXPECT_TRUE(logged("oversized"));
}

TEST_F(PipeTest, SilentClientIsDroppedAfterHelloTimeout) {
    auto c = connect();
    EXPECT_FALSE(c.receive(3s));
    EXPECT_TRUE(c.closed());
    EXPECT_TRUE(logged("sent nothing in time"));
}

TEST_F(PipeTest, ClientLimitThenSlotIsFreedAgain) {
    auto a = connect();
    auto b = connect();
    hello(a);
    hello(b);
    DWORD error = 0;
    EXPECT_FALSE(platform::PipeClient::connect(config.name, error, 300ms));
    EXPECT_EQ(error, static_cast<DWORD>(ERROR_PIPE_BUSY));
    {
        auto gone = std::move(a);  // closes when it leaves this scope
    }
    auto c = platform::PipeClient::connect(config.name, error);  // waits for the freed slot
    ASSERT_TRUE(c) << "slot not freed, error " << error;
    hello(*c);
}

TEST_F(PipeTest, SecondServerCannotTakeTheName) {
    platform::PipeServer squatter(hub, config, [](const std::string&) {});
    std::string error;
    EXPECT_FALSE(squatter.start(error));
    EXPECT_NE(error.find("already"), std::string::npos) << error;
}

TEST_F(PipeTest, SecurityDescriptorAllowsOnlyThisUserAndSystem) {
    const auto sid = platform::current_user_sid();
    ASSERT_FALSE(sid.empty());
    const auto sddl = platform::pipe_sddl(sid);
    EXPECT_NE(sddl.find(L"(A;;GA;;;" + sid + L")"), std::wstring::npos);
    EXPECT_NE(sddl.find(L"(A;;GA;;;SY)"), std::wstring::npos);
    EXPECT_NE(sddl.find(L"(D;;GA;;;NU)"), std::wstring::npos);
    EXPECT_EQ(sddl.find(L";;;WD)"), std::wstring::npos);  // no Everyone
    EXPECT_EQ(sddl.find(L";;;BA)"), std::wstring::npos);  // no Administrators group
    EXPECT_NE(sddl.find(L"S:(ML;;NW;;;ME)"), std::wstring::npos);
}

// "Another account": the same token with our user SID made deny-only. Windows then treats the
// caller as not being us, which is exactly what a different user looks like to the pipe's DACL.
TEST_F(PipeTest, OtherAccountIsRefusedByWindows) {
    auto token = own_token();
    const auto sid_text = platform::current_user_sid();
    PSID sid = nullptr;
    ASSERT_TRUE(ConvertStringSidToSidW(sid_text.c_str(), &sid));
    SID_AND_ATTRIBUTES disable{sid, 0};
    HANDLE restricted = nullptr;
    ASSERT_TRUE(CreateRestrictedToken(token.get(), 0, 1, &disable, 0, nullptr, 0, nullptr, &restricted));
    LocalFree(sid);
    platform::UniqueHandle r(restricted);

    DWORD error = 0;
    as_token(r.get(), [&] { EXPECT_FALSE(platform::PipeClient::connect(config.name, error)); });
    EXPECT_EQ(error, static_cast<DWORD>(ERROR_ACCESS_DENIED));

    // Control: our normal token gets in.
    EXPECT_TRUE(platform::PipeClient::connect(config.name, error)) << error;
}

// A sandboxed (Low integrity) process running as this user must not be able to write to it.
TEST_F(PipeTest, LowIntegrityClientIsRefused) {
    auto token = own_token();
    HANDLE dup = nullptr;
    ASSERT_TRUE(DuplicateTokenEx(token.get(), TOKEN_ALL_ACCESS, nullptr, SecurityImpersonation, TokenPrimary, &dup));
    platform::UniqueHandle low(dup);
    PSID low_sid = nullptr;
    ASSERT_TRUE(ConvertStringSidToSidW(L"S-1-16-4096", &low_sid));
    TOKEN_MANDATORY_LABEL tml{{low_sid, SE_GROUP_INTEGRITY}};
    ASSERT_TRUE(SetTokenInformation(low.get(), TokenIntegrityLevel, &tml,
                                    sizeof(tml) + GetLengthSid(low_sid)));
    LocalFree(low_sid);

    DWORD error = 0;
    as_token(low.get(), [&] { EXPECT_FALSE(platform::PipeClient::connect(config.name, error)); });
    EXPECT_EQ(error, static_cast<DWORD>(ERROR_ACCESS_DENIED));
}

TEST_F(PipeTest, StopWithClientsConnectedIsClean) {
    auto a = connect();
    hello(a);
    server->stop();
    EXPECT_FALSE(a.receive(1s));
    EXPECT_TRUE(a.closed());
    EXPECT_EQ(hub.client_count(), 0u);
}

}  // namespace
