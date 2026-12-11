// Native checks of the Windows network readers. They act only on sockets the test opens itself
// on the loopback address, so no traffic leaves the PC and no real connection is asserted on.
#include "platform/windows_network.h"

#include <gtest/gtest.h>

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>

namespace {

using nlohmann::json;

struct Winsock {
    Winsock() { WSADATA data{}; started = WSAStartup(MAKEWORD(2, 2), &data) == 0; }
    ~Winsock() { if (started) WSACleanup(); }
    bool started = false;
};

struct Socket {
    SOCKET handle = INVALID_SOCKET;
    explicit Socket(SOCKET s) : handle(s) {}
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    ~Socket() { if (handle != INVALID_SOCKET) closesocket(handle); }
};

unsigned bound_port(SOCKET s) {
    sockaddr_in address{};
    int size = sizeof(address);
    if (getsockname(s, reinterpret_cast<sockaddr*>(&address), &size) != 0) return 0;
    return ntohs(address.sin_port);
}

sockaddr_in loopback(unsigned short port = 0) {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return address;
}

TEST(NetworkWindows, FindsItsOwnLoopbackListenerAndConnectionByPortAndPid) {
    const Winsock winsock;
    ASSERT_TRUE(winsock.started);
    const Socket listener(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    auto address = loopback();
    ASSERT_EQ(bind(listener.handle, reinterpret_cast<sockaddr*>(&address), sizeof(address)), 0);
    ASSERT_EQ(listen(listener.handle, 1), 0);
    const auto port = bound_port(listener.handle);
    ASSERT_NE(port, 0u);
    const Socket client(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    auto target = loopback(static_cast<unsigned short>(port));
    ASSERT_EQ(connect(client.handle, reinterpret_cast<sockaddr*>(&target), sizeof(target)), 0);
    const Socket accepted(accept(listener.handle, nullptr, nullptr));
    ASSERT_NE(accepted.handle, INVALID_SOCKET);

    const auto pid = GetCurrentProcessId();
    const auto by_port = pc::platform::network_connections({{"port", port}});
    ASSERT_EQ(by_port["state"], "ok") << by_port["available"].dump();
    bool listening = false, established = false;
    for (const auto& row : by_port["rows"]) {
        EXPECT_EQ(row["local_port"], port);
        if (row["pid"] != pid || row["protocol"] != "tcp4") continue;
        if (row["listening"].get<bool>()) {
            listening = true;
            EXPECT_EQ(row["local_address"], "127.0.0.1");
            EXPECT_TRUE(row["remote_address"].is_null());
        } else {
            established = true;  // the accepted side: local port is the listener's port
            EXPECT_EQ(row["remote_address"], "127.0.0.1");
            EXPECT_EQ(row["tcp_state"], MIB_TCP_STATE_ESTAB);
        }
    }
    EXPECT_TRUE(listening);
    EXPECT_TRUE(established);

    const auto by_pid = pc::platform::network_connections({{"pid", pid}});
    ASSERT_FALSE(by_pid["rows"].empty());
    for (const auto& row : by_pid["rows"]) EXPECT_EQ(row["pid"], pid);
}

TEST(NetworkWindows, ListsAUdpSocketAsABindingWithNoPeer) {
    const Winsock winsock;
    ASSERT_TRUE(winsock.started);
    const Socket udp(socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP));
    auto address = loopback();
    ASSERT_EQ(bind(udp.handle, reinterpret_cast<sockaddr*>(&address), sizeof(address)), 0);
    const auto port = bound_port(udp.handle);
    const auto result = pc::platform::network_connections({{"port", port}, {"pid", GetCurrentProcessId()}});
    ASSERT_EQ(result["rows"].size(), 1u) << "exactly this test's socket";
    const auto& row = result["rows"][0];
    EXPECT_EQ(row["protocol"], "udp4");
    EXPECT_FALSE(row["listening"].get<bool>());
    EXPECT_TRUE(row["remote_address"].is_null());
    EXPECT_TRUE(row["remote_port"].is_null());
    EXPECT_TRUE(row["tcp_state"].is_null());
}

TEST(NetworkWindows, ConfigurationReadsDnsAndHostsWithoutLookups) {
    // Read-only: adapter DNS settings and the hosts file. Only the shape is checked, so nothing
    // about this PC's network ends up in test output.
    const auto config = pc::platform::network_configuration();
    ASSERT_TRUE(config.contains("dns_state"));
    EXPECT_TRUE(config["dns_state"] == "ok" || config["dns_state"] == "unavailable");
    EXPECT_TRUE(config["dns"].is_object() || config["dns"].is_array());
    EXPECT_TRUE(config["lan_adapters"].is_array());
    ASSERT_TRUE(config["hosts"].is_object());
    EXPECT_TRUE(config["hosts"].contains("state"));
    if (config["hosts"].contains("contents") && config["hosts"]["contents"].is_string())
        EXPECT_LE(config["hosts"]["contents"].get<std::string>().size(), 64u * 1024u);
}

}  // namespace
