// Copyright 2026, MyIME Authors.
//
// Licensed under the same license as Mozc.

#include "gui/config_dialog/zenzai_gpu_devices.h"

#include <optional>
#include <vector>

#include "testing/gunit.h"

namespace mozc::gui {
namespace {

TEST(ZenzaiGpuDevicesTest, MatchesCaseInsensitiveSubstring) {
  EXPECT_TRUE(ZenzaiGpuSelectorMatches("NVIDIA GeForce RTX 5060", "geFORCE"));
  EXPECT_FALSE(ZenzaiGpuSelectorMatches("NVIDIA GeForce RTX 5060", "Radeon"));
  EXPECT_FALSE(ZenzaiGpuSelectorMatches("RTX", "RTX 5060"));
  EXPECT_FALSE(ZenzaiGpuSelectorMatches("", "GPU"));
}

TEST(ZenzaiGpuDevicesTest, EmptyQueryMatches) {
  EXPECT_TRUE(ZenzaiGpuSelectorMatches("NVIDIA GeForce RTX 5060", ""));
  EXPECT_TRUE(ZenzaiGpuSelectorMatches("", ""));
}

TEST(ZenzaiGpuDevicesTest, ResolvesFirstNameOrDescriptionMatch) {
  const std::vector<ZenzaiGpuDevice> devices = {
      {"Vulkan0", "NVIDIA GeForce RTX 5060 Ti"},
      {"Vulkan1", "NVIDIA GeForce RTX 5060"},
      {"Vulkan2", "AMD Radeon"},
  };
  EXPECT_EQ(ResolveZenzaiGpuSelector(devices, "vULKAN"), 0);
  EXPECT_EQ(ResolveZenzaiGpuSelector(devices, "RTX 5060"), 0);
  EXPECT_EQ(ResolveZenzaiGpuSelector(devices, "vulkan1"), 1);
  EXPECT_EQ(ResolveZenzaiGpuSelector(devices, "radeon"), 2);
  EXPECT_EQ(ResolveZenzaiGpuSelector(devices, ""), std::nullopt);
  EXPECT_EQ(ResolveZenzaiGpuSelector(devices, "Intel"), std::nullopt);
  EXPECT_EQ(ResolveZenzaiGpuSelector({}, "Vulkan"), std::nullopt);
}

TEST(ZenzaiGpuDevicesTest, SelectorPrefersDescription) {
  const std::vector<ZenzaiGpuDevice> devices = {
      {"Vulkan0", "NVIDIA GeForce RTX 5060"},
      {"Vulkan1", "AMD Radeon"},
  };
  EXPECT_EQ(ZenzaiGpuSelectorFor(devices, 0), "NVIDIA GeForce RTX 5060");
  EXPECT_EQ(ZenzaiGpuSelectorFor(devices, 1), "AMD Radeon");
}

TEST(ZenzaiGpuDevicesTest, SelectorUsesNameForDuplicateDescription) {
  const std::vector<ZenzaiGpuDevice> devices = {
      {"Vulkan0", "NVIDIA GeForce RTX 5060"},
      {"Vulkan1", "NVIDIA GeForce RTX 5060"},
  };
  EXPECT_EQ(ZenzaiGpuSelectorFor(devices, 0), "NVIDIA GeForce RTX 5060");
  EXPECT_EQ(ZenzaiGpuSelectorFor(devices, 1), "Vulkan1");
}

TEST(ZenzaiGpuDevicesTest, SelectorUsesNameWhenEarlierDescriptionMatches) {
  const std::vector<ZenzaiGpuDevice> devices = {
      {"Vulkan0", "NVIDIA GeForce RTX 5060 Ti"},
      {"Vulkan1", "NVIDIA GeForce RTX 5060"},
  };
  EXPECT_EQ(ZenzaiGpuSelectorFor(devices, 1), "Vulkan1");
}

}  // namespace
}  // namespace mozc::gui
