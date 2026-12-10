#pragma once

// Groups file extensions into the categories the Space page shows ("Video", "Documents", ...).

#include <span>
#include <string_view>

namespace pc {

// The extension of a file name, without the dot, or empty ("archive.tar.gz" -> "gz";
// ".gitignore" -> ""; "README" -> ""). Not lower-cased.
std::string_view extension_of(std::string_view name);

// Category for a lower-case extension; "Other" if unknown, "No extension" if empty.
std::string_view category_of(std::string_view lower_extension);

// Every category name, in display order.
std::span<const std::string_view> categories();

}  // namespace pc
