#include "core/sqlite_file_limit.h"

#include <atomic>
#include <cstring>
#include <limits>
#include <new>
#include <stdexcept>
#include <string>

namespace pc {
namespace {

struct CappedFile {
    sqlite3_file file;
    sqlite3_file* native;
    sqlite3_int64 limit;
};

CappedFile& capped(sqlite3_file* file) {
    return *reinterpret_cast<CappedFile*>(file);
}

const sqlite3_io_methods file_methods{
    1,  // Rollback journal only, with no shared-memory or memory-mapped file methods.
    [](sqlite3_file* file) {
        auto* native = capped(file).native;
        const int result = native->pMethods->xClose(native);
        file->pMethods = nullptr;
        return result;
    },
    [](sqlite3_file* file, void* output, int length, sqlite3_int64 offset) {
        auto* native = capped(file).native;
        return native->pMethods->xRead(native, output, length, offset);
    },
    [](sqlite3_file* file, const void* bytes, int length, sqlite3_int64 offset) {
        auto& state = capped(file);
        if (offset < 0 || length < 0 || offset > state.limit - length) {
            return SQLITE_FULL;
        }
        return state.native->pMethods->xWrite(state.native, bytes, length, offset);
    },
    [](sqlite3_file* file, sqlite3_int64 size) {
        auto& state = capped(file);
        if (size < 0 || size > state.limit) {
            return SQLITE_FULL;
        }
        return state.native->pMethods->xTruncate(state.native, size);
    },
    [](sqlite3_file* file, int flags) {
        auto* native = capped(file).native;
        return native->pMethods->xSync(native, flags);
    },
    [](sqlite3_file* file, sqlite3_int64* output) {
        auto* native = capped(file).native;
        return native->pMethods->xFileSize(native, output);
    },
    [](sqlite3_file* file, int lock) {
        auto* native = capped(file).native;
        return native->pMethods->xLock(native, lock);
    },
    [](sqlite3_file* file, int lock) {
        auto* native = capped(file).native;
        return native->pMethods->xUnlock(native, lock);
    },
    [](sqlite3_file* file, int* output) {
        auto* native = capped(file).native;
        return native->pMethods->xCheckReservedLock(native, output);
    },
    [](sqlite3_file* file, int operation, void* argument) {
        // Native preallocation would bypass xWrite's size check.
        if (operation == SQLITE_FCNTL_SIZE_HINT || operation == SQLITE_FCNTL_CHUNK_SIZE) {
            return SQLITE_OK;
        }
        auto* native = capped(file).native;
        return native->pMethods->xFileControl(native, operation, argument);
    },
    [](sqlite3_file* file) {
        auto* native = capped(file).native;
        return native->pMethods->xSectorSize(native);
    },
    [](sqlite3_file* file) {
        auto* native = capped(file).native;
        return native->pMethods->xDeviceCharacteristics(native);
    },
    nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
};

}  // namespace

struct SqliteFileLimit::Impl {
    sqlite3_vfs methods{};
    sqlite3_vfs* native = sqlite3_vfs_find(nullptr);
    std::string name;
    sqlite3_int64 database;
    sqlite3_int64 journal;

    static Impl& state(sqlite3_vfs* vfs) { return *static_cast<Impl*>(vfs->pAppData); }

    static int open(sqlite3_vfs* vfs, const char* path, sqlite3_file* file,
                    int flags, int* actual_flags) {
        auto& limit = state(vfs);
        auto* entry = new (file) CappedFile{};
        if ((flags & (SQLITE_OPEN_MAIN_DB | SQLITE_OPEN_MAIN_JOURNAL)) == 0) {
            return SQLITE_CANTOPEN;  // Temporary SQL tables live in memory.
        }
        entry->limit = (flags & SQLITE_OPEN_MAIN_DB) != 0 ? limit.database : limit.journal;
        entry->native = reinterpret_cast<sqlite3_file*>(entry + 1);
        std::memset(entry->native, 0, static_cast<std::size_t>(limit.native->szOsFile));

        const int opened = limit.native->xOpen(limit.native, path, entry->native, flags, actual_flags);
        auto* native_file = entry->native;
        if (opened != SQLITE_OK) {
            if (native_file->pMethods) {
                native_file->pMethods->xClose(native_file);
            }
            return opened;
        }

        sqlite3_int64 current_size = 0;
        const int measured = native_file->pMethods->xFileSize(native_file, &current_size);
        if (measured != SQLITE_OK || current_size > entry->limit) {
            native_file->pMethods->xClose(native_file);
            return measured == SQLITE_OK ? SQLITE_FULL : measured;
        }
        entry->file.pMethods = &file_methods;
        return SQLITE_OK;
    }

    Impl(std::uint64_t database_bytes, std::uint64_t journal_bytes) {
        constexpr auto largest = static_cast<std::uint64_t>(std::numeric_limits<sqlite3_int64>::max());
        if (!native || database_bytes == 0 || journal_bytes == 0 ||
            database_bytes > largest || journal_bytes > largest) {
            throw std::invalid_argument("Invalid SQLite file limits or unavailable native VFS");
        }
        database = static_cast<sqlite3_int64>(database_bytes);
        journal = static_cast<sqlite3_int64>(journal_bytes);

        static std::atomic<unsigned> sequence{0};
        name = "panopticontrol-" + std::to_string(sequence++);
        methods.iVersion = 1;
        methods.szOsFile = static_cast<int>(sizeof(CappedFile)) + native->szOsFile;
        methods.mxPathname = native->mxPathname;
        methods.zName = name.c_str();
        methods.pAppData = this;
        methods.xOpen = open;
        methods.xDelete = [](sqlite3_vfs* vfs, const char* path, int sync) {
            auto* base = state(vfs).native;
            return base->xDelete(base, path, sync);
        };
        methods.xAccess = [](sqlite3_vfs* vfs, const char* path, int flags, int* exists) {
            auto* base = state(vfs).native;
            return base->xAccess(base, path, flags, exists);
        };
        methods.xFullPathname = [](sqlite3_vfs* vfs, const char* path, int length, char* output) {
            auto* base = state(vfs).native;
            return base->xFullPathname(base, path, length, output);
        };
        methods.xRandomness = [](sqlite3_vfs* vfs, int length, char* output) {
            auto* base = state(vfs).native;
            return base->xRandomness(base, length, output);
        };
        methods.xSleep = [](sqlite3_vfs* vfs, int microseconds) {
            auto* base = state(vfs).native;
            return base->xSleep(base, microseconds);
        };
        methods.xCurrentTime = [](sqlite3_vfs* vfs, double* output) {
            auto* base = state(vfs).native;
            if (base->xCurrentTime) {
                return base->xCurrentTime(base, output);
            }
            sqlite3_int64 milliseconds = 0;
            const int result = base->xCurrentTimeInt64(base, &milliseconds);
            *output = static_cast<double>(milliseconds) / 86400000.0;
            return result;
        };
        methods.xGetLastError = [](sqlite3_vfs* vfs, int length, char* output) {
            auto* base = state(vfs).native;
            return base->xGetLastError ? base->xGetLastError(base, length, output) : 0;
        };
        if (sqlite3_vfs_register(&methods, 0) != SQLITE_OK) {
            throw std::runtime_error("Could not register SQLite file limits");
        }
    }

    ~Impl() { sqlite3_vfs_unregister(&methods); }
};

SqliteFileLimit::SqliteFileLimit(std::uint64_t database_bytes, std::uint64_t journal_bytes)
    : impl_(std::make_unique<Impl>(database_bytes, journal_bytes)) {}

SqliteFileLimit::~SqliteFileLimit() = default;

const char* SqliteFileLimit::name() const { return impl_->name.c_str(); }

}  // namespace pc
