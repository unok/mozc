// Copyright 2026 AzooKey Project.
// All rights reserved.

#include "converter/engine_config.h"

#include "testing/gunit.h"

namespace mozc {
namespace {

// Hermetic registry readers use the same defaults as the config dialog.
TEST(EngineConfigTest, RegistrySettingsUseDefaultsInHermeticMode) {
#ifdef _WIN32
  ASSERT_TRUE(IsHermeticTestMode());
#endif
  EXPECT_EQ(IsZenzaiUserEnabled(), kDefaultZenzaiEnabled);
  EXPECT_EQ(IsTypoCorrectionEnabled(), kDefaultTypoCorrectionEnabled);
  EXPECT_EQ(IsIdleResuggestEnabled(), kDefaultIdleResuggest);
  EXPECT_EQ(IsTypoCorrectionUseAiEnabled(), kDefaultTypoCorrectionUseAi);
  // IsZenzaiGpuEnabled has a separate hermetic environment override.
  EXPECT_EQ(internal::ReadHkcuMozcDwordAsBool(L"ZenzaiUseGpu",
                                           kDefaultZenzaiUseGpu),
            kDefaultZenzaiUseGpu);
  EXPECT_TRUE(GetPassthroughImeOffKeys().empty());
}

// The target sets MYIME_HERMETIC_TEST=1 before process startup. These calls
// must never read the user's registry, even if GPU selection is configured.
TEST(EngineConfigTest, GpuDeviceIsEmptyInHermeticMode) {
#ifdef _WIN32
  EXPECT_TRUE(IsHermeticTestMode());
#endif
  EXPECT_TRUE(internal::ReadHkcuMozcString(L"ZenzaiGpuDevice").empty());
  EXPECT_TRUE(GetZenzaiGpuDevice().empty());
}

}  // namespace
}  // namespace mozc
