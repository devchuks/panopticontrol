#include "core/paths.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <set>
#include <stdexcept>

namespace fs = std::filesystem;
using namespace pc;

namespace {

fs::path fresh_dir(const char* name) {
    const fs::path dir = fs::path(PANOPTICONTROL_TEST_DATA_DIR) / name;
    fs::remove_all(dir);
    return dir;
}

void write_file(const fs::path& p, std::size_t bytes) {
    fs::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary);
    out << std::string(bytes, 'a');
}

}  // namespace

TEST(DataDir, PrepareCreatesTheFolders) {
    const DataDir d(fresh_dir("paths_create"));
    d.prepare();
    EXPECT_TRUE(fs::is_directory(d.logs()));
    EXPECT_TRUE(fs::is_directory(d.temp()));
}

TEST(DataDir, PrepareEmptiesTempButKeepsLogs) {
    const DataDir d(fresh_dir("paths_clear"));
    d.prepare();
    write_file(d.temp() / "leftover.tmp", 10);
    write_file(d.temp() / "sub" / "deep.tmp", 10);
    write_file(d.logs() / "app.log", 10);

    d.prepare();  // like a restart after a crash
    EXPECT_TRUE(fs::is_empty(d.temp()));
    EXPECT_TRUE(fs::exists(d.logs() / "app.log"));
}

TEST(DataDir, TempPathsAreUniqueAndInsideTemp) {
    const DataDir d(fresh_dir("paths_temp"));
    std::set<fs::path> seen;
    for (int i = 0; i < 100; ++i) {
        const fs::path p = d.make_temp_file_path("job");
        EXPECT_EQ(p.parent_path(), d.temp());
        EXPECT_TRUE(seen.insert(p).second) << "duplicate " << p;
    }
}

TEST(DataDir, RefusesUnsafeRoots) {
    EXPECT_THROW(DataDir(fs::path()).prepare(), std::invalid_argument);
    EXPECT_THROW(DataDir(fs::path("relative/folder")).prepare(), std::invalid_argument);
    EXPECT_THROW(DataDir(fs::current_path().root_path()).prepare(), std::invalid_argument);
}

TEST(DataDir, DefaultIsAbsoluteAndNamedForTheApp) {
    const fs::path p = default_data_dir();
    EXPECT_TRUE(p.is_absolute());
#ifdef _WIN32
    EXPECT_EQ(p.filename(), "Panopticontrol");
#else
    EXPECT_EQ(p.filename(), "panopticontrol");
#endif
}

TEST(FolderSize, AddsUpAllFiles) {
    const fs::path dir = fresh_dir("paths_size");
    write_file(dir / "a.bin", 1000);
    write_file(dir / "sub" / "b.bin", 234);
    EXPECT_EQ(folder_size(dir), 1234u);
}

TEST(FolderSize, MissingFolderIsZero) {
    EXPECT_EQ(folder_size(fresh_dir("paths_missing")), 0u);
}
