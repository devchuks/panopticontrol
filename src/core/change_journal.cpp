#include "core/change_journal.h"

#include <algorithm>
#include <limits>

namespace pc {
namespace {

template<class T>
T little_endian(std::span<const std::byte> bytes, std::size_t offset) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < sizeof(T); ++i) {
        value |= std::uint64_t{std::to_integer<unsigned char>(bytes[offset + i])} << (i * 8);
    }
    return static_cast<T>(value);
}

}  // namespace

bool JournalRange::contains(const JournalCursor& saved) const {
    return first >= 0 && lowest_valid >= 0 && saved.volume == end.volume &&
           saved.journal == end.journal && saved.next >= std::max(first, lowest_valid) &&
           saved.next <= end.next;
}

std::optional<JournalBatch> decode_journal_batch(std::int64_t start, std::span<const std::byte> bytes) {
    constexpr std::size_t cursor_bytes = 8;
    constexpr std::size_t v2_header = 60;
    if (bytes.size() < cursor_bytes || bytes.size() > journal_buffer_bytes || start < 0) {
        return std::nullopt;
    }
    JournalBatch result;
    result.next = little_endian<std::int64_t>(bytes, 0);
    if (result.next < start) return std::nullopt;

    auto previous = start - 1;
    for (auto remaining = bytes.subspan(cursor_bytes); !remaining.empty();) {
        if (remaining.size() < v2_header) return std::nullopt;
        const auto length = little_endian<std::uint32_t>(remaining, 0);
        const auto major = little_endian<std::uint16_t>(remaining, 4);
        const auto usn = little_endian<std::int64_t>(remaining, 24);
        const auto name_bytes = little_endian<std::uint16_t>(remaining, 56);
        const auto name_at = little_endian<std::uint16_t>(remaining, 58);
        if (major != 2 || length < v2_header || length % 8 != 0 || length > remaining.size() ||
            name_at < v2_header || name_at > length || name_at % 2 != 0 ||
            name_bytes % 2 != 0 || name_bytes > length - name_at ||
            usn <= previous || usn >= result.next) {
            return std::nullopt;
        }
        previous = usn;
        const auto slot = FileRef::from(little_endian<std::uint64_t>(remaining, 8)).record;
        const auto reason = little_endian<std::uint32_t>(remaining, 40);
        // A transient create+delete still marks the slot dirty. A previous occupant of this slot
        // may be in the snapshot, and rereading the slot is the way to prove whether it is vacant.
        if (slot >= 16 && slot < std::numeric_limits<std::uint32_t>::max() &&
            (reason & 0x00ffffffu) != 0) {
            result.slots.push_back(static_cast<std::uint32_t>(slot));
        }
        remaining = remaining.subspan(length);
    }
    std::sort(result.slots.begin(), result.slots.end());
    result.slots.erase(std::unique(result.slots.begin(), result.slots.end()), result.slots.end());
    return result;
}

}  // namespace pc
