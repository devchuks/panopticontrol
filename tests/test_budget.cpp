#include "core/budget.h"

#include <gtest/gtest.h>

using namespace pc;

namespace {

constexpr std::uint64_t mib = 1024ull * 1024ull;

Usage calm() {
    Usage u;
    u.private_bytes = 40 * mib;
    u.cpu_percent = 0.5;
    u.handles = 150;
    u.threads = 3;
    u.data_dir_bytes = 1 * mib;
    return u;
}

}  // namespace

TEST(Budget, NothingOverMeansNoViolations) {
    EXPECT_TRUE(find_violations(calm(), Limits{}).empty());
}

TEST(Budget, EachResourceIsChecked) {
    const Limits l;
    Usage u = calm();
    u.private_bytes = l.max_private_bytes + 1;
    u.cpu_percent = l.max_cpu_percent + 1;
    u.handles = l.max_handles + 1;
    u.threads = l.max_threads + 1;
    u.data_dir_bytes = l.max_data_dir_bytes + 1;
    EXPECT_EQ(find_violations(u, l).size(), 5u);
}

TEST(Budget, ExactlyAtTheLimitIsAllowed) {
    const Limits l;
    Usage u = calm();
    u.private_bytes = l.max_private_bytes;
    u.handles = l.max_handles;
    EXPECT_TRUE(find_violations(u, l).empty());
}

TEST(Budget, FileListHasItsOwnAllowance) {
    const Limits l;
    Usage u = calm();
    u.file_index_bytes = 150 * mib;                  // a ~2 million name C: list
    u.private_bytes = 40 * mib + u.file_index_bytes;  // 190 MB in all: fine
    EXPECT_TRUE(find_violations(u, l).empty());

    u.private_bytes = l.max_private_bytes + u.file_index_bytes + 1;  // the rest grew too much
    ASSERT_EQ(find_violations(u, l).size(), 1u);
    EXPECT_EQ(find_violations(u, l)[0].value, static_cast<double>(l.max_private_bytes + 1));

    u.file_index_bytes = l.max_file_index_bytes + 100 * mib;  // only the allowance is excused
    u.private_bytes = l.max_private_bytes + u.file_index_bytes;
    EXPECT_EQ(find_violations(u, l).size(), 1u);
}

TEST(BudgetJudge, MemoryOverStopsAtOnce) {
    BudgetJudge judge;
    Usage u = calm();
    u.private_bytes = 200 * mib;
    const Verdict v = judge.judge(u);
    ASSERT_TRUE(v.stop);
    ASSERT_EQ(v.reasons.size(), 1u);
    EXPECT_EQ(v.reasons[0].resource, Resource::memory);
}

TEST(BudgetJudge, CpuNeedsFiveReadingsInARow) {
    BudgetJudge judge;  // cpu_strikes_to_stop = 5
    Usage busy = calm();
    busy.cpu_percent = 50.0;
    for (int i = 0; i < 4; ++i) {
        const Verdict v = judge.judge(busy);
        EXPECT_FALSE(v.stop) << "reading " << i;
        EXPECT_EQ(v.warnings.size(), 1u);
    }
    const Verdict fifth = judge.judge(busy);
    EXPECT_TRUE(fifth.stop);
    ASSERT_EQ(fifth.reasons.size(), 1u);
    EXPECT_EQ(fifth.reasons[0].resource, Resource::cpu);
}

TEST(BudgetJudge, ACalmReadingResetsTheCpuCount) {
    BudgetJudge judge;
    Usage busy = calm();
    busy.cpu_percent = 50.0;
    for (int i = 0; i < 4; ++i) {
        judge.judge(busy);
    }
    EXPECT_FALSE(judge.judge(calm()).stop);
    EXPECT_EQ(judge.cpu_strikes(), 0);
    for (int i = 0; i < 4; ++i) {
        EXPECT_FALSE(judge.judge(busy).stop);
    }
}

TEST(Budget, DescribeIsReadable) {
    EXPECT_EQ(describe({Resource::memory, 140.0 * mib, 135.0 * mib}),
              "memory 140.0 MB over limit 135.0 MB");
    EXPECT_EQ(describe({Resource::cpu, 12.5, 5.0}), "cpu 12.5% over limit 5.0%");
    EXPECT_EQ(describe({Resource::handles, 2500, 2000}), "handles 2500 over limit 2000");
}
