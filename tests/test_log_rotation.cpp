#include "core/log.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace fs = std::filesystem;
using namespace pc;

namespace {

fs::path fresh_dir(const char* name) {
    const fs::path dir = fs::path(PANOPTICONTROL_TEST_DATA_DIR) / name;
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

std::string read_all(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

LogConfig small_config(const fs::path& dir) {
    LogConfig c;
    c.dir = dir;
    c.base_name = "test";
    c.max_file_bytes = 8 * 1024;
    c.max_files = 3;
    return c;
}

}  // namespace

TEST(RotatingLog, StaysUnderItsCapNoMatterHowMuchIsWritten) {
    const fs::path dir = fresh_dir("log_cap");
    RotatingLog log(small_config(dir));
    const std::string msg(100, 'x');
    for (int i = 0; i < 1000; ++i) {  // ~130 KB written into a 24 KB budget
        log.info(msg + " #" + std::to_string(i));
    }

    EXPECT_TRUE(fs::exists(log.file_path(0)));
    EXPECT_TRUE(fs::exists(log.file_path(1)));
    EXPECT_TRUE(fs::exists(log.file_path(2)));
    EXPECT_FALSE(fs::exists(log.file_path(3)));  // never more than max_files

    std::uintmax_t total = 0;
    for (const auto& entry : fs::directory_iterator(dir)) {
        EXPECT_LE(entry.file_size(), 8u * 1024u) << entry.path();
        total += entry.file_size();
    }
    EXPECT_LE(total, 3u * 8u * 1024u);
}

TEST(RotatingLog, NewestLinesAreKeptOldestAreDropped) {
    const fs::path dir = fresh_dir("log_order");
    RotatingLog log(small_config(dir));
    for (int i = 0; i < 1000; ++i) {
        log.info("line " + std::to_string(i) + std::string(80, '.'));
    }
    const std::string current = read_all(log.file_path(0));
    EXPECT_NE(current.find("line 999."), std::string::npos);

    std::string everything;
    for (int i = 0; i < 3; ++i) {
        everything += read_all(log.file_path(i));
    }
    EXPECT_EQ(everything.find("line 0."), std::string::npos);
}

TEST(RotatingLog, LineHasTimeLevelAndMessage) {
    const fs::path dir = fresh_dir("log_format");
    {
        RotatingLog log(small_config(dir));
        log.warn("disk almost full");
    }
    const std::string text = read_all(dir / "test.log");
    // e.g. "2026-12-10T14:03:07.123Z WARN  disk almost full\n"
    EXPECT_NE(text.find("Z WARN  disk almost full\n"), std::string::npos) << text;
    EXPECT_EQ(text[4], '-');
    EXPECT_EQ(text[10], 'T');
}

TEST(RotatingLog, VeryLongMessagesAreCut) {
    const fs::path dir = fresh_dir("log_long");
    RotatingLog log(small_config(dir));
    log.info(std::string(100'000, 'y'));
    EXPECT_LT(fs::file_size(log.file_path(0)), RotatingLog::max_line_bytes + 64);
}

TEST(RotatingLog, AppendsAcrossRestarts) {
    const fs::path dir = fresh_dir("log_restart");
    {
        RotatingLog log(small_config(dir));
        log.info("first run");
    }
    {
        RotatingLog log(small_config(dir));
        log.info("second run");
    }
    const std::string text = read_all(dir / "test.log");
    EXPECT_NE(text.find("first run"), std::string::npos);
    EXPECT_NE(text.find("second run"), std::string::npos);
}
