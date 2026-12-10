#include "core/mft_parser.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <deque>

#include <array>
#include <cstdint>

namespace {

void put_word(std::span<std::byte> bytes, std::size_t offset, std::uint16_t value) {
    bytes[offset] = static_cast<std::byte>(value & 0xff);
    bytes[offset + 1] = static_cast<std::byte>(value >> 8);
}

std::array<std::byte, 1024> protected_record() {
    std::array<std::byte, 1024> record{std::byte{'F'}, std::byte{'I'}, std::byte{'L'}, std::byte{'E'}};
    put_word(record, 4, 48);
    put_word(record, 6, 3);
    put_word(record, 48, 0xb57c);
    put_word(record, 50, 0x0123);
    put_word(record, 52, 0x89ab);
    put_word(record, 510, 0xb57c);
    put_word(record, 1022, 0xb57c);
    return record;
}

}  // namespace

TEST(MftParser, RestoresBothProtectedWords) {
    auto record = protected_record();
    auto expected = record;
    put_word(expected, 510, 0x0123);
    put_word(expected, 1022, 0x89ab);

    EXPECT_TRUE(pc::restore_mft_record(record));
    EXPECT_EQ(record, expected);
}

TEST(MftParser, LeavesRecordUntouchedWhenALaterMarkerDoesNotMatch) {
    auto record = protected_record();
    put_word(record, 1022, 0x1111);
    const auto before = record;

    EXPECT_FALSE(pc::restore_mft_record(record));
    EXPECT_EQ(record, before);
}

TEST(MftParser, RejectsMarkersThatWouldComeFromTheFirstTrailer) {
    auto record = protected_record();
    put_word(record, 4, 506);
    put_word(record, 506, 0xb57c);
    put_word(record, 508, 0x0123);
    const auto before = record;

    EXPECT_FALSE(pc::restore_mft_record(record));
    EXPECT_EQ(record, before);
}

TEST(MftParser, RejectsWrongWordCount) {
    auto record = protected_record();
    put_word(record, 6, 2);

    EXPECT_FALSE(pc::restore_mft_record(record));
}

TEST(MftParser, RejectsTruncatedInputAndWrongSignature) {
    auto record = protected_record();
    EXPECT_FALSE(pc::restore_mft_record(std::span(record).first(1023)));

    record[0] = std::byte{'B'};
    EXPECT_FALSE(pc::restore_mft_record(record));
}

// ---------- parse_file_record ----------

#include "fakes/mft_builder.h"

namespace {

using pc::test::RecordBuilder;

// The parsed names point into the record's bytes, so those must outlive the result: keep every
// test record alive until the test program ends.
pc::ParsedRecord parse_ok(const RecordBuilder& b) {
    static std::deque<std::vector<std::byte>> keep;
    auto& bytes = keep.emplace_back(b.build());
    EXPECT_TRUE(pc::restore_mft_record(bytes));
    const auto plain = b.plain();
    EXPECT_TRUE(std::equal(bytes.begin() + 0x38, bytes.end(), plain.begin() + 0x38));  // all but the fixup array
    pc::ParsedRecord r;
    EXPECT_TRUE(pc::parse_file_record(bytes, r));
    return r;
}

}  // namespace

TEST(MftRecord, ReadsTimesAttributesNamesAndResidentData) {
    const auto r = parse_ok(RecordBuilder(7)
                                .standard_info(pc::attr::hidden | pc::attr::system, 133'000'000'000'000'000ull)
                                .file_name(5, 5, u"PROGRA~1", pc::NameSpace::dos)
                                .file_name(5, 5, u"Program notes.txt", pc::NameSpace::win32)
                                .resident_data(300));
    EXPECT_TRUE(r.in_use);
    EXPECT_FALSE(r.is_directory);
    EXPECT_EQ(r.sequence, 7);
    EXPECT_EQ(r.base.record, 0u);
    EXPECT_EQ(r.attributes, pc::attr::hidden | pc::attr::system);
    EXPECT_EQ(r.modified, 133'000'000'000'000'000ull);
    ASSERT_EQ(r.names.size(), 2u);
    EXPECT_EQ(r.names[0].space, pc::NameSpace::dos);
    EXPECT_EQ(r.names[1].name, u"Program notes.txt");
    EXPECT_EQ(r.names[1].parent.record, 5u);
    EXPECT_EQ(r.names[1].parent.sequence, 5);
    EXPECT_TRUE(r.has_data);
    EXPECT_EQ(r.data_size, 300u);
    EXPECT_EQ(r.data_allocated, 0u);  // stored inside the record itself
}

TEST(MftRecord, NonResidentCompressedAndWindowsCompressedSizes) {
    auto r = parse_ok(RecordBuilder().nonresident_data(10'000'000, 10'002'432));
    EXPECT_EQ(r.data_size, 10'000'000u);
    EXPECT_EQ(r.data_allocated, 10'002'432u);

    // NTFS-compressed: the compressed size is what the file takes on disk.
    r = parse_ok(RecordBuilder().nonresident_data(1 << 20, 1 << 20, u"", 0, 256 * 1024, 0x0001));
    EXPECT_EQ(r.data_allocated, 256u * 1024);

    // Windows' own compression: the main stream is sparse (nothing on disk), the real bytes
    // live in the WofCompressedData stream. Other named streams are ignored.
    r = parse_ok(RecordBuilder()
                     .nonresident_data(500'000, 0, u"", 0, 0, 0x8000)
                     .nonresident_data(200'000, 204'800, u"WofCompressedData")
                     .resident_data(80, u"Zone.Identifier"));
    EXPECT_EQ(r.data_size, 500'000u);
    EXPECT_EQ(r.data_allocated, 0u);
    EXPECT_TRUE(r.has_wof);
    EXPECT_EQ(r.wof_allocated, 204'800u);
}

TEST(MftRecord, LaterDataPiecesAndExtensionRecords) {
    // A piece of $DATA that doesn't start at cluster 0 carries no sizes.
    auto r = parse_ok(RecordBuilder(3, false, pc::test::file_ref(40, 2)).nonresident_data(0, 0, u"", 9000));
    EXPECT_EQ(r.base.record, 40u);
    EXPECT_EQ(r.base.sequence, 2);
    EXPECT_FALSE(r.has_data);
}

TEST(MftRecord, NotInUseAndDirectory) {
    auto r = parse_ok(RecordBuilder(1, false, 0, false).file_name(5, 5, u"gone.txt"));
    EXPECT_FALSE(r.in_use);
    EXPECT_TRUE(r.names.empty());
    r = parse_ok(RecordBuilder(1, true).file_name(5, 5, u"Users"));
    EXPECT_TRUE(r.is_directory);
}

TEST(MftRecord, RejectsAttributesThatRunOffTheRecord) {
    using B = RecordBuilder;
    // Length past the used size.
    std::vector<std::byte> bad(0x18);
    B::put<std::uint32_t>(bad, 0, pc::attr_type::file_name);
    B::put<std::uint32_t>(bad, 4, 0x4000);
    auto bytes = B().raw(bad).plain();
    pc::ParsedRecord r;
    EXPECT_FALSE(pc::parse_file_record(bytes, r));

    // Zero-length attribute would loop forever.
    B::put<std::uint32_t>(bad, 4, 0);
    bytes = B().raw(bad).plain();
    EXPECT_FALSE(pc::parse_file_record(bytes, r));

    // A file name claiming more characters than its value holds.
    bytes = B().file_name(5, 5, u"abc").plain();
    const std::size_t first = pc::test::RecordBuilder::align8(0x30 + 3 * 2);
    bytes[first + 0x18 + 0x40] = std::byte{200};
    EXPECT_FALSE(pc::parse_file_record(bytes, r));

    // Missing end marker: the used size cuts the attribute list short.
    bytes = B().file_name(5, 5, u"abc").plain();
    B::put<std::uint32_t>(bytes, 0x18, static_cast<std::uint32_t>(first + 8));
    EXPECT_FALSE(pc::parse_file_record(bytes, r));
}

TEST(MftRecord, ListsTheRecordsNamedInAnAttributeList) {
    const auto r = parse_ok(RecordBuilder(40).standard_info(0, 0).attribute_list({40, 900, 900, 901}));
    EXPECT_EQ(r.attribute_records, (std::vector<std::uint64_t>{40, 900, 901}));
    EXPECT_FALSE(r.attribute_list_elsewhere);
}

