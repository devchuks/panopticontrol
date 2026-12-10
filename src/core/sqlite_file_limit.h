#pragma once

#ifdef _WIN32
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <cstdint>
#include <memory>

namespace pc {

// Wraps the default SQLite file interface. The connection must close before this wrapper.
class SqliteFileLimit {
public:
    SqliteFileLimit(std::uint64_t database_bytes, std::uint64_t journal_bytes);
    ~SqliteFileLimit();
    const char* name() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pc
