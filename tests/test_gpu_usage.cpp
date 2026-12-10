#include "core/gpu_usage.h"

#include <gtest/gtest.h>

using pc::gpu_adapter_key;
using pc::gpu_usage_by_adapter;

TEST(GpuUsage, AdapterKeyFromEngineAndMemoryNames) {
    EXPECT_EQ(gpu_adapter_key("pid_1234_luid_0x00000000_0x0000d1b3_phys_0_eng_3_engtype_videodecode"),
              "luid_0x00000000_0x0000d1b3_phys_0");
    EXPECT_EQ(gpu_adapter_key("luid_0x00000000_0x0000d1b3_phys_0"), "luid_0x00000000_0x0000d1b3_phys_0");
    EXPECT_EQ(gpu_adapter_key("_total"), std::nullopt);
    EXPECT_EQ(gpu_adapter_key("luid_0x0_0x1_phys_"), std::nullopt);
}

TEST(GpuUsage, BusiestEngineSummedOverProcesses) {
    const auto busy = gpu_usage_by_adapter({
        // Adapter A: 3D engine used by two programs (20 + 15), video decode by one (30).
        {"pid_1_luid_0x0_0xa_phys_0_eng_0_engtype_3d", 20},
        {"pid_2_luid_0x0_0xa_phys_0_eng_0_engtype_3d", 15},
        {"pid_1_luid_0x0_0xa_phys_0_eng_3_engtype_videodecode", 30},
        // Adapter B: idle.
        {"pid_1_luid_0x0_0xb_phys_0_eng_0_engtype_3d", 0},
        {"not a gpu counter", 99},
    });
    ASSERT_EQ(busy.size(), 2u);
    EXPECT_DOUBLE_EQ(busy.at("luid_0x0_0xa_phys_0"), 35);  // 3D: 20 + 15 beats video's 30
    EXPECT_DOUBLE_EQ(busy.at("luid_0x0_0xb_phys_0"), 0);
}

TEST(GpuUsage, CappedAtOneHundred) {
    const auto busy = gpu_usage_by_adapter({{"pid_1_luid_0x0_0xa_phys_0_eng_0_engtype_3d", 80},
                                            {"pid_2_luid_0x0_0xa_phys_0_eng_0_engtype_3d", 70}});
    EXPECT_DOUBLE_EQ(busy.at("luid_0x0_0xa_phys_0"), 100);
}
