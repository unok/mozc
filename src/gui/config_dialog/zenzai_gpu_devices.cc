// Copyright 2026, MyIME Authors.
//
// Licensed under the same license as Mozc.

#include "gui/config_dialog/zenzai_gpu_devices.h"

#include <algorithm>
#include <limits>

#ifdef _WIN32
#include <windows.h>
#endif  // _WIN32

namespace mozc::gui {
namespace {
#ifdef _WIN32
std::optional<std::wstring> Utf8ToWide(std::string_view text) {
  if (text.empty()) {
    return std::wstring();
  }
  if (text.size() > static_cast<size_t>((std::numeric_limits<int>::max)())) {
    return std::nullopt;
  }
  const int length = static_cast<int>(text.size());
  const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), length, nullptr, 0);
  if (size == 0) {
    return std::nullopt;
  }
  std::wstring result(size, L'\0');
  if (MultiByteToWideChar(CP_UTF8, 0, text.data(), length, result.data(), size) ==
      0) {
    return std::nullopt;
  }
  return result;
}

template <typename T>
T ResolveFunction(HMODULE ggml, HMODULE base, const char* name) {
  FARPROC function = GetProcAddress(ggml, name);
  if (function == nullptr) {
    function = GetProcAddress(base, name);
  }
  return reinterpret_cast<T>(function);
}
#else
char AsciiLower(char c) {
  return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
}
#endif  // _WIN32
}  // namespace

std::optional<std::vector<ZenzaiGpuDevice>> EnumerateZenzaiGpuDevices() {
#ifdef _WIN32
  std::wstring path(32768, L'\0');
  const DWORD length =
      GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
  if (length == 0 || length >= path.size()) {
    return std::nullopt;
  }
  path.resize(length);
  const size_t separator = path.find_last_of(L"\\/");
  if (separator == std::wstring::npos) {
    return std::nullopt;
  }
  path.resize(separator + 1);
  constexpr DWORD kLoadFlags =
      LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32;
  // Never FreeLibrary: ggml's global registry retains pointers into these DLLs;
  // unloading them at exit previously caused a hang.
  const HMODULE ggml =
      LoadLibraryExW((path + L"ggml.dll").c_str(), nullptr, kLoadFlags);
  const HMODULE base =
      LoadLibraryExW((path + L"ggml-base.dll").c_str(), nullptr, kLoadFlags);
  if (ggml == nullptr || base == nullptr) {
    return std::nullopt;
  }
  struct BackendReg;
  struct BackendDevice;
  const auto load = ResolveFunction<BackendReg* (*)(const char*)>(
      ggml, base, "ggml_backend_load");
  const auto count = ResolveFunction<size_t (*)(BackendReg*)>(
      ggml, base, "ggml_backend_reg_dev_count");
  const auto get = ResolveFunction<BackendDevice* (*)(BackendReg*, size_t)>(
      ggml, base, "ggml_backend_reg_dev_get");
  const auto name = ResolveFunction<const char* (*)(BackendDevice*)>(
      ggml, base, "ggml_backend_dev_name");
  const auto description = ResolveFunction<const char* (*)(BackendDevice*)>(
      ggml, base, "ggml_backend_dev_description");
  const auto type = ResolveFunction<int (*)(BackendDevice*)>(
      ggml, base, "ggml_backend_dev_type");
  if (!load || !count || !get || !name || !description || !type) {
    return std::nullopt;
  }
  const std::wstring vulkan_path = path + L"ggml-vulkan.dll";
  const int size = WideCharToMultiByte(CP_UTF8, 0, vulkan_path.c_str(), -1,
                                     nullptr, 0, nullptr, nullptr);
  if (size == 0) {
    return std::nullopt;
  }
  std::string utf8_path(size, '\0');
  if (WideCharToMultiByte(CP_UTF8, 0, vulkan_path.c_str(), -1, utf8_path.data(),
                          size, nullptr, nullptr) == 0) {
    return std::nullopt;
  }
  BackendReg* reg = load(utf8_path.c_str());
  if (reg == nullptr) {
    return std::nullopt;
  }
  std::vector<ZenzaiGpuDevice> devices;
  const size_t device_count = count(reg);
  for (size_t i = 0; i < device_count; ++i) {
    BackendDevice* device = get(reg, i);
    if (device == nullptr) {
      return std::nullopt;
    }
    if (type(device) != 1) {  // GGML_BACKEND_DEVICE_TYPE_GPU
      continue;
    }
    const char* device_name = name(device);
    const char* device_description = description(device);
    if (device_name == nullptr || device_description == nullptr) {
      return std::nullopt;
    }
    devices.push_back({device_name, device_description});
  }
  return devices;
#else
  return std::nullopt;
#endif  // _WIN32
}

bool ZenzaiGpuSelectorMatches(std::string_view text, std::string_view query) {
  if (query.empty()) {
    return true;
  }
  if (text.empty()) {
    return false;
  }
#ifdef _WIN32
  const auto wide_text = Utf8ToWide(text);
  const auto wide_query = Utf8ToWide(query);
  return wide_text && wide_query &&
         FindStringOrdinal(FIND_FROMSTART, wide_text->data(),
                           static_cast<int>(wide_text->size()),
                           wide_query->data(),
                           static_cast<int>(wide_query->size()), TRUE) >= 0;
#else
  return std::search(text.begin(), text.end(), query.begin(), query.end(),
                     [](char a, char b) {
                       return AsciiLower(a) == AsciiLower(b);
                     }) != text.end();
#endif  // _WIN32
}

std::optional<size_t> ResolveZenzaiGpuSelector(
    const std::vector<ZenzaiGpuDevice>& devices, std::string_view selector) {
  if (selector.empty()) {
    return std::nullopt;
  }
  for (size_t i = 0; i < devices.size(); ++i) {
    if (ZenzaiGpuSelectorMatches(devices[i].name, selector) ||
        ZenzaiGpuSelectorMatches(devices[i].description, selector)) {
      return i;
    }
  }
  return std::nullopt;
}

std::string ZenzaiGpuSelectorFor(const std::vector<ZenzaiGpuDevice>& devices,
                                size_t index) {
  const ZenzaiGpuDevice& device = devices.at(index);
  if (ResolveZenzaiGpuSelector(devices, device.description) == index) {
    return device.description;
  }
  if (ResolveZenzaiGpuSelector(devices, device.name) == index) {
    return device.name;
  }
  return device.name;
}

}  // namespace mozc::gui
