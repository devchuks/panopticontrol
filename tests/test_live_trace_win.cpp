#include "platform/windows_live_trace.h"

#include <gtest/gtest.h>
#include <windows.h>
#include <evntcons.h>

#include <array>
#include <cstring>

namespace {

constexpr GUID tcp{0x9a280ac0, 0xc8e0, 0x11d1, {0x84, 0xe2, 0, 0xc0, 0x4f, 0xb9, 0x98, 0xa2}};
constexpr GUID udp{0xbf3a50c5, 0xa9c9, 0x4988, {0xa0, 0x05, 0x2d, 0xf0, 0xb7, 0xc8, 0x0f, 0x80}};
constexpr GUID disk{0x3d6fa8d4, 0xfe05, 0x11d0, {0x9d, 0xda, 0, 0xc0, 0x4f, 0xd7, 0xba, 0x7c}};
constexpr GUID thread{0x3d6fa8d1, 0xfe05, 0x11d0, {0x9d, 0xda, 0, 0xc0, 0x4f, 0xd7, 0xba, 0x7c}};

struct Record {
    std::array<unsigned char, 64> data{};
    EVENT_RECORD record{};

    Record(GUID provider, UCHAR opcode, UCHAR version) {
        auto& header = record.EventHeader;
        header.ProviderId = provider;
        header.EventDescriptor.Opcode = opcode;
        header.EventDescriptor.Version = version;
        header.ProcessId = 999;
        header.ThreadId = 998;
        header.TimeStamp.QuadPart = 20'000'000;
        record.UserData = data.data();
        record.UserDataLength = static_cast<USHORT>(data.size());
    }

    template<class T>
    void put(std::size_t at, T value) { std::memcpy(data.data() + at, &value, sizeof(value)); }
};

using pc::platform::TraceEventKind;
using pc::platform::decode_live_event;

TEST(WindowsLiveTrace, NetworkUsesPayloadPidAndIgnoresRetransmits) {
    Record event(tcp, 10, 2);
    event.put(0, 42u);
    event.put(4, 600u);
    auto decoded = decode_live_event(event.record, 10'000'000);
    ASSERT_TRUE(decoded);
    EXPECT_EQ(decoded->kind, TraceEventKind::sent);
    EXPECT_EQ(decoded->subject, 42u);
    EXPECT_EQ(decoded->bytes, 600u);
    event.record.EventHeader.EventDescriptor.Opcode = 14;
    EXPECT_FALSE(decode_live_event(event.record, 10'000'000));
}

TEST(WindowsLiveTrace, DecodesIpv6UdpReceiveAndRejectsTruncation) {
    Record event(udp, 27, 2);
    event.put(0, 42u);
    event.put(4, 800u);
    auto decoded = decode_live_event(event.record, 10'000'000);
    ASSERT_TRUE(decoded);
    EXPECT_EQ(decoded->kind, TraceEventKind::received);
    EXPECT_EQ(decoded->bytes, 800u);
    event.record.UserDataLength = 7;
    EXPECT_FALSE(decode_live_event(event.record, 10'000'000));
}

TEST(WindowsLiveTrace, DiskUsesIssuingTidAndTheBeginningOfIo) {
    Record event(disk, 11, 3);
    event.record.EventHeader.Flags = EVENT_HEADER_FLAG_64_BIT_HEADER;
    event.put(8, 4096u);
    event.put(40, std::uint64_t{100'000});
    event.put(48, 456u);
    auto decoded = decode_live_event(event.record, 10'000'000);
    ASSERT_TRUE(decoded);
    EXPECT_EQ(decoded->kind, TraceEventKind::disk_written);
    EXPECT_EQ(decoded->subject, 456u);
    EXPECT_EQ(decoded->bytes, 4096u);
    EXPECT_EQ(decoded->at, 19'900'000u);
    event.record.UserDataLength = 48;
    EXPECT_FALSE(decode_live_event(event.record, 10'000'000));
}

TEST(WindowsLiveTrace, ThreadRundownUsesPayloadIds) {
    Record event(thread, 3, 2);
    event.put(0, 45u);
    event.put(4, 91u);
    auto decoded = decode_live_event(event.record, 10'000'000);
    ASSERT_TRUE(decoded);
    EXPECT_EQ(decoded->kind, TraceEventKind::thread_start);
    EXPECT_EQ(decoded->subject, 91u);
    EXPECT_EQ(decoded->pid, 45u);
}

}  // namespace
