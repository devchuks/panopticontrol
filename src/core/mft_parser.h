#pragma once

#include <cstddef>
#include <span>

namespace pc {

// Check the update-sequence markers in an NTFS 3 file record and restore the protected bytes.
// The supplied buffer is changed only if every check succeeds.
bool restore_mft_record(std::span<std::byte> record) noexcept;

}  // namespace pc
