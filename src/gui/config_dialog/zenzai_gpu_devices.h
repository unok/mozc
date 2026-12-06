// Copyright 2026, MyIME Authors.
//
// Licensed under the same license as Mozc.

#ifndef MOZC_GUI_CONFIG_DIALOG_ZENZAI_GPU_DEVICES_H_
#define MOZC_GUI_CONFIG_DIALOG_ZENZAI_GPU_DEVICES_H_

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mozc::gui {

struct ZenzaiGpuDevice {
  std::string name;
  std::string description;
};

// nullopt means detection failed; an empty vector means no GPUs were found.
std::optional<std::vector<ZenzaiGpuDevice>> EnumerateZenzaiGpuDevices();
bool ZenzaiGpuSelectorMatches(std::string_view text, std::string_view query);
std::optional<size_t> ResolveZenzaiGpuSelector(
    const std::vector<ZenzaiGpuDevice>& devices, std::string_view selector);
std::string ZenzaiGpuSelectorFor(const std::vector<ZenzaiGpuDevice>& devices,
                                size_t index);

}  // namespace mozc::gui

#endif  // MOZC_GUI_CONFIG_DIALOG_ZENZAI_GPU_DEVICES_H_
