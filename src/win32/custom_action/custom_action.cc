// Copyright 2010-2021, Google Inc.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//     * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//     * Redistributions in binary form must reproduce the above
// copyright notice, this list of conditions and the following disclaimer
// in the documentation and/or other materials provided with the
// distribution.
//     * Neither the name of Google Inc. nor the names of its
// contributors may be used to endorse or promote products derived from
// this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

#include "win32/custom_action/custom_action.h"

// clang-format off
#include <windows.h>
#include <atlbase.h>
#include <msiquery.h>
#include <wow64apiset.h>
#include <wininet.h>
#include <shlobj.h>
#include <bcrypt.h>
// clang-format on

#pragma comment(lib, "wininet.lib")
#pragma comment(lib, "bcrypt.lib")

#ifndef NT_SUCCESS
#define NT_SUCCESS(Status) (((NTSTATUS)(Status)) >= 0)
#endif

#undef StrCat  // NOLINT: TODO: triggers clang-tidy, defined by windows.h.


#include <cstdarg>
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "base/const.h"
#include "base/process.h"
#include "base/system_util.h"
#include "base/url.h"
#include "base/version.h"
#include "base/win32/scoped_com.h"
#include "base/win32/wide_char.h"
#include "base/win32/win_sandbox.h"
#include "base/win32/win_util.h"
#include "client/client.h"
#include "client/client_interface.h"
#include "config/config_handler.h"
#include "renderer/renderer_client.h"
#include "win32/base/input_dll.h"
#include "win32/base/omaha_util.h"
#include "win32/base/tsf_profile.h"
#include "win32/base/tsf_registrar.h"
#include "win32/base/uninstall_helper.h"
#include "win32/cache_service/cache_service_manager.h"
#include "win32/custom_action/resource.h"

#if !defined(NDEBUG)
#include <atlstr.h>
#endif  // !NDEBUG

#ifdef _DEBUG
#define DEBUG_BREAK_FOR_DEBUGGER()                                      \
  ::OutputDebugStringA(                                                 \
      (mozc::Version::GetMozcVersion() + ": " + __FUNCTION__).c_str()); \
  if (::IsDebuggerPresent()) {                                          \
    __debugbreak();                                                     \
  }
#else  // _DEBUG
#define DEBUG_BREAK_FOR_DEBUGGER()
#endif  // _DEBUG

namespace {

using mozc::win32::OmahaUtil;

HMODULE g_module = nullptr;

std::wstring GetMozcComponentPath(const absl::string_view filename) {
  return mozc::win32::Utf8ToWide(
      absl::StrCat(mozc::SystemUtil::GetServerDirectory(), "\\", filename));
}

// Retrieves the value for an installer property.
// Returns an empty string if a property corresponding to |name| is not found or
// error occurs.
std::wstring GetProperty(MSIHANDLE msi, std::wstring_view name) {
  DWORD num_buf = 0;
  // Obtains the size of the property's string, without null termination.
  // Note: |MsiGetProperty()| requires non-null writable buffer.
  std::wstring buf;
  UINT result =
      MsiGetProperty(msi, std::wstring(name).c_str(), buf.data(), &num_buf);
  if (result != ERROR_MORE_DATA) {
    return L"";
  }

  buf.resize(num_buf);
  // add 1 for null termination
  num_buf += 1;
  result =
      MsiGetProperty(msi, std::wstring(name).c_str(), buf.data(), &num_buf);
  if (result != ERROR_SUCCESS) {
    return L"";
  }

  return buf;
}

bool SetProperty(MSIHANDLE msi, const std::wstring_view name,
                 const std::wstring_view value) {
  if (MsiSetProperty(msi, std::wstring(name).c_str(),
                     std::wstring(value).c_str()) != ERROR_SUCCESS) {
    return false;
  }
  return true;
}

std::wstring FormatMessageByResourceId(int resourceID, ...) {
  wchar_t format_message[4096];
  {
    const int length = ::LoadString(g_module, resourceID, format_message,
                                    std::size(format_message));
    if (length <= 0 || std::size(format_message) <= length) {
      return L"";
    }
  }
  va_list va_args = nullptr;
  va_start(va_args, resourceID);

  wchar_t buffer[4096];  // should be less than 64KB.
  // TODO(yukawa): Use message table instead of string table.
  {
    const DWORD num_chars =
        ::FormatMessage(FORMAT_MESSAGE_FROM_STRING, format_message, 0, 0,
                        &buffer[0], std::size(buffer), &va_args);
    va_end(va_args);

    if (num_chars == 0 || num_chars >= std::size(buffer)) {
      return L"";
    }
  }

  return buffer;
}

std::wstring GetVersionHeader() {
  return FormatMessageByResourceId(IDS_FORMAT_VERSION_INFO,
                                   mozc::Version::GetMozcVersionW().c_str());
}

bool WriteOmahaErrorById(int resource_id) {
  wchar_t buffer[4096];
  const int length =
      ::LoadString(g_module, resource_id, buffer, std::size(buffer));
  if (length <= 0 || std::size(buffer) <= length) {
    return false;
  }

  return OmahaUtil::WriteOmahaError(buffer, GetVersionHeader());
}

template <size_t num_elements>
bool WriteOmahaError(const wchar_t (&function)[num_elements], int line) {
#if !defined(NDEBUG)
  ATL::CStringW log;
  log.Format(L"%s: %s; %s(%d)", L"WriteOmahaError: ",
             mozc::Version::GetMozcVersionW().c_str(), function, line);
  ::OutputDebugStringW(log);
#endif  // !defined(NDEBUG)
  const std::wstring& message =
      FormatMessageByResourceId(IDS_FORMAT_FUNCTION_AND_LINE, function, line);
  return OmahaUtil::WriteOmahaError(message, GetVersionHeader());
}

// Compose an error message based on the function name and line number.
// This message will be displayed by Omaha meta installer on the error
// dialog.
#define LOG_ERROR_FOR_OMAHA() WriteOmahaError(_T(__FUNCTION__), __LINE__)

}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD ul_reason_for_call,
                      LPVOID reserved) {
  switch (ul_reason_for_call) {
    case DLL_PROCESS_ATTACH:
      g_module = module;
      break;
    case DLL_PROCESS_DETACH:
      g_module = nullptr;
      break;
    case DLL_THREAD_ATTACH:
    case DLL_THREAD_DETACH:
      break;
  }

  return TRUE;
}

// [Return='ignore']
UINT __stdcall EnsureAllApplicationPackagesPermisssions(MSIHANDLE msi_handle) {
  DEBUG_BREAK_FOR_DEBUGGER();
  if (!mozc::WinSandbox::EnsureAllApplicationPackagesPermisssion(
          GetMozcComponentPath(mozc::kMozcServerName),
          mozc::WinSandbox::AppContainerVisibilityType::kProgramFiles)) {
    return ERROR_INSTALL_FAILURE;
  }
  if (!mozc::WinSandbox::EnsureAllApplicationPackagesPermisssion(
          GetMozcComponentPath(mozc::kMozcRenderer),
          mozc::WinSandbox::AppContainerVisibilityType::kProgramFiles)) {
    return ERROR_INSTALL_FAILURE;
  }
  if (!mozc::WinSandbox::EnsureAllApplicationPackagesPermisssion(
          GetMozcComponentPath(mozc::kMozcTIP32),
          mozc::WinSandbox::AppContainerVisibilityType::kProgramFiles)) {
    return ERROR_INSTALL_FAILURE;
  }
  if (!mozc::WinSandbox::EnsureAllApplicationPackagesPermisssion(
          GetMozcComponentPath(mozc::kMozcTIP64),
          mozc::WinSandbox::AppContainerVisibilityType::kProgramFiles)) {
    return ERROR_INSTALL_FAILURE;
  }
  return ERROR_SUCCESS;
}

// [Return='ignore']
UINT __stdcall OpenUninstallSurveyPage(MSIHANDLE msi_handle) {
  DEBUG_BREAK_FOR_DEBUGGER();
  mozc::Process::OpenBrowser(
      mozc::url::GetUninstallationSurveyUrl(mozc::Version::GetMozcVersion()));
  return ERROR_SUCCESS;
}

UINT __stdcall ShutdownServer(MSIHANDLE msi_handle) {
  DEBUG_BREAK_FOR_DEBUGGER();
  std::unique_ptr<mozc::client::ClientInterface> server_client(
      mozc::client::ClientFactory::NewClient());
  if (server_client->PingServer()) {
    if (!server_client->Shutdown()) {
      // This is not fatal as Windows Installer can replace executables even
      // when they still are running. Just log error then go ahead.
      LOG_ERROR_FOR_OMAHA();
    }
  }
  std::unique_ptr<mozc::renderer::RendererClient> renderer_client =
      mozc::renderer::RendererClient::Create();
  if (!renderer_client->Shutdown(true)) {
    // This is not fatal as Windows Installer can replace executables even when
    // they are still running. Just log error then go ahead.
    LOG_ERROR_FOR_OMAHA();
  }
  return ERROR_SUCCESS;
}

// [Return='ignore']
UINT __stdcall RestoreUserIMEEnvironment(MSIHANDLE msi_handle) {
  DEBUG_BREAK_FOR_DEBUGGER();
  const bool result =
      mozc::win32::UninstallHelper::RestoreUserIMEEnvironmentMain();
  return result ? ERROR_SUCCESS : ERROR_INSTALL_FAILURE;
}

// [Return='ignore']
// Hides the cancel button on a progress dialog shown by the installer shows.
// Please see the following page for details.
// http://msdn.microsoft.com/en-us/library/aa368791(VS.85).aspx
UINT __stdcall HideCancelButton(MSIHANDLE msi_handle) {
  DEBUG_BREAK_FOR_DEBUGGER();
  PMSIHANDLE record = MsiCreateRecord(2);
  if (!record) {
    return ERROR_INSTALL_FAILURE;
  }
  if ((ERROR_SUCCESS != MsiRecordSetInteger(record, 1, 2) ||
       ERROR_SUCCESS != MsiRecordSetInteger(record, 2, 0))) {
    return ERROR_INSTALL_FAILURE;
  }
  MsiProcessMessage(msi_handle, INSTALLMESSAGE_COMMONDATA, record);
  return ERROR_SUCCESS;
}

UINT __stdcall InitialInstallation(MSIHANDLE msi_handle) {
  DEBUG_BREAK_FOR_DEBUGGER();

  // Write a general error message in case any unexpected error occurs.
  WriteOmahaErrorById(IDS_UNEXPECTED_ERROR);

  return ERROR_SUCCESS;
}

UINT __stdcall InitialInstallationCommit(MSIHANDLE msi_handle) {
  DEBUG_BREAK_FOR_DEBUGGER();

  // Set error code 0, which means success.
  OmahaUtil::ClearOmahaError();
  return ERROR_SUCCESS;
}

UINT __stdcall EnableTipProfile(MSIHANDLE msi_handle) {
  bool is_service = false;
  if (::mozc::WinUtil::IsServiceAccount(&is_service) && is_service) {
    // Do nothing if this is a service account.
    return ERROR_SUCCESS;
  }

  wchar_t clsid[64] = {};
  if (!::StringFromGUID2(::mozc::win32::TsfProfile::GetTextServiceGuid(), clsid,
                         std::size(clsid))) {
    // Do not care about errors.
    return ERROR_SUCCESS;
  }
  wchar_t profile_id[64] = {};
  if (!::StringFromGUID2(::mozc::win32::TsfProfile::GetProfileGuid(),
                         profile_id, std::size(profile_id))) {
    // Do not care about errors.
    return ERROR_SUCCESS;
  }

  // 0x0411 == MAKELANGID(LANG_JAPANESE, SUBLANG_JAPANESE_JAPAN)
  const auto desc = ::mozc::win32::StrCatW(L"0x0411:", clsid, profile_id);

  // Do not care about errors.
  ::InstallLayoutOrTip(desc.c_str(), 0);
  return ERROR_SUCCESS;
}

UINT __stdcall FixupConfigFilePermission(MSIHANDLE msi_handle) {
  bool is_service = false;
  if (::mozc::WinUtil::IsServiceAccount(&is_service) && is_service) {
    // Do nothing if this is a service account.
    return ERROR_SUCCESS;
  }

  // Check the file permission of "config1.db" if exists to ensure that
  // "ALL APPLICATION PACKAGES" have read access to it.
  // See https://github.com/google/mozc/issues/1076 for details.
  ::mozc::config::ConfigHandler::FixupFilePermissionForWindows();

  // Return always ERROR_SUCCESS regardless of the result, as not being able
  // to fixup the permission is not problematic enough to block installation
  // and upgrading.
  return ERROR_SUCCESS;
}

UINT __stdcall SaveCustomActionData(MSIHANDLE msi_handle) {
  DEBUG_BREAK_FOR_DEBUGGER();
  // store the CHANNEL value specified in the command line argument for
  // WriteApValue.
  const std::wstring channel = GetProperty(msi_handle, L"CHANNEL");
  if (!channel.empty()) {
    if (!SetProperty(msi_handle, L"WriteApValue", channel)) {
      LOG_ERROR_FOR_OMAHA();
      return ERROR_INSTALL_FAILURE;
    }
  }

  // store the original ap value for WriteApValueRollback.
  const std::wstring ap_value = OmahaUtil::ReadChannel();
  if (!SetProperty(msi_handle, L"WriteApValueRollback", ap_value.c_str())) {
    LOG_ERROR_FOR_OMAHA();
    return ERROR_INSTALL_FAILURE;
  }

  // store the current settings of the cache service.
  std::wstring backup;
  if (!mozc::CacheServiceManager::BackupStateAsString(&backup)) {
    LOG_ERROR_FOR_OMAHA();
    return ERROR_INSTALL_FAILURE;
  }
  if (!SetProperty(msi_handle, L"RestoreServiceState", backup.c_str())) {
    LOG_ERROR_FOR_OMAHA();
    return ERROR_INSTALL_FAILURE;
  }
  if (!SetProperty(msi_handle, L"RestoreServiceStateRollback",
                   backup.c_str())) {
    LOG_ERROR_FOR_OMAHA();
    return ERROR_INSTALL_FAILURE;
  }
  return ERROR_SUCCESS;
}

// [Return='ignore']
// This function is used for the following CustomActions:
// "RestoreServiceState" and "RestoreServiceStateRollback"
UINT __stdcall RestoreServiceState(MSIHANDLE msi_handle) {
  DEBUG_BREAK_FOR_DEBUGGER();
  const std::wstring& backup = GetProperty(msi_handle, L"CustomActionData");
  if (!mozc::CacheServiceManager::RestoreStateFromString(backup)) {
    return ERROR_INSTALL_FAILURE;
  }

  return ERROR_SUCCESS;
}

// [Return='ignore']
UINT __stdcall StopCacheService(MSIHANDLE msi_handle) {
  DEBUG_BREAK_FOR_DEBUGGER();
  if (!mozc::CacheServiceManager::EnsureServiceStopped()) {
    return ERROR_INSTALL_FAILURE;
  }

  return ERROR_SUCCESS;
}

UINT __stdcall WriteApValue(MSIHANDLE msi_handle) {
  DEBUG_BREAK_FOR_DEBUGGER();
  const std::wstring channel = GetProperty(msi_handle, L"CustomActionData");
  if (channel.empty()) {
    // OK. Does not change ap value when CustomActionData is not found.
    return ERROR_SUCCESS;
  }

  const bool result = OmahaUtil::WriteChannel(channel);
  if (!result) {
    LOG_ERROR_FOR_OMAHA();
    return ERROR_INSTALL_FAILURE;
  }
  return ERROR_SUCCESS;
}

UINT __stdcall WriteApValueRollback(MSIHANDLE msi_handle) {
  DEBUG_BREAK_FOR_DEBUGGER();
  const std::wstring ap_value = GetProperty(msi_handle, L"CustomActionData");
  if (ap_value.empty()) {
    // The ap value did not originally exist so attempt to delete the value.
    if (!OmahaUtil::ClearChannel()) {
      LOG_ERROR_FOR_OMAHA();
      return ERROR_INSTALL_FAILURE;
    }
    return ERROR_SUCCESS;
  }

  // Restore the original ap value.
  if (!OmahaUtil::WriteChannel(ap_value)) {
    LOG_ERROR_FOR_OMAHA();
    return ERROR_INSTALL_FAILURE;
  }
  return ERROR_SUCCESS;
}

UINT __stdcall RegisterTIP(MSIHANDLE msi_handle) {
  DEBUG_BREAK_FOR_DEBUGGER();
  mozc::ScopedCOMInitializer com_initializer;
  HRESULT result = S_OK;

  // Register 64-bit TIP COM server.
  // Unlike 32-bit TIP DLL, which is always x86, the expected 64-bit TIP DLL
  // can be x64 or ARM64X depending on the target environment.
  USHORT process_machine = IMAGE_FILE_MACHINE_UNKNOWN;
  USHORT native_machine = IMAGE_FILE_MACHINE_UNKNOWN;
  result = IsWow64Process2(::GetCurrentProcess(), &process_machine,
                           &native_machine);
  const bool is_arm64_machine =
      SUCCEEDED(result) && native_machine == IMAGE_FILE_MACHINE_ARM64;
  const std::wstring tip64_path = GetMozcComponentPath(
      is_arm64_machine ? mozc::kMozcTIP64X : mozc::kMozcTIP64);

  result = mozc::win32::TsfRegistrar::RegisterCOMServer(
      tip64_path.c_str(), tip64_path.length(),
      mozc::win32::COMServerBitness::k64bit);
  if (FAILED(result)) {
    LOG_ERROR_FOR_OMAHA();
    UnregisterTIP(msi_handle);
    return ERROR_INSTALL_FAILURE;
  }

  // Register 32-bit TIP COM server.
  const std::wstring tip32_path = GetMozcComponentPath(mozc::kMozcTIP32);
  result = mozc::win32::TsfRegistrar::RegisterCOMServer(
      tip32_path.c_str(), tip32_path.length(),
      mozc::win32::COMServerBitness::k32bit);
  if (FAILED(result)) {
    LOG_ERROR_FOR_OMAHA();
    UnregisterTIP(msi_handle);
    return ERROR_INSTALL_FAILURE;
  }

  // Register profiles and categories.
  // The path here is to retrieve Win32 resources such as icon and product name,
  // which does not need to match the native CPU architecture. Here we use
  // 32-bit TIP DLL as it is always installed even on an ARM64 target.
  result = mozc::win32::TsfRegistrar::RegisterProfiles(tip32_path);
  if (FAILED(result)) {
    LOG_ERROR_FOR_OMAHA();
    UnregisterTIP(msi_handle);
    return ERROR_INSTALL_FAILURE;
  }

  result = mozc::win32::TsfRegistrar::RegisterCategories();
  if (FAILED(result)) {
    LOG_ERROR_FOR_OMAHA();
    UnregisterTIP(msi_handle);
    return ERROR_INSTALL_FAILURE;
  }

  return ERROR_SUCCESS;
}

UINT __stdcall RegisterTIPRollback(MSIHANDLE msi_handle) {
  DEBUG_BREAK_FOR_DEBUGGER();
  return UnregisterTIP(msi_handle);
}

// [Return='ignore']
UINT __stdcall UnregisterTIP(MSIHANDLE msi_handle) {
  DEBUG_BREAK_FOR_DEBUGGER();
  mozc::ScopedCOMInitializer com_initializer;

  mozc::win32::TsfRegistrar::UnregisterCategories();
  mozc::win32::TsfRegistrar::UnregisterProfiles();
  mozc::win32::TsfRegistrar::UnregisterCOMServer(
      mozc::win32::COMServerBitness::k64bit);
  mozc::win32::TsfRegistrar::UnregisterCOMServer(
      mozc::win32::COMServerBitness::k32bit);

  return ERROR_SUCCESS;
}

// [Return='ignore']
UINT __stdcall UnregisterTIPRollback(MSIHANDLE msi_handle) {
  DEBUG_BREAK_FOR_DEBUGGER();
  return RegisterTIP(msi_handle);
}

namespace {
// Zenzai model download configuration
// SYSTEM権限でダウンロードして Program Files に書き込むため、ブランチ参照
// (resolve/main) ではなくコミット固定 + SHA256 照合で内容を不変にする。
// モデル更新時は revision / sha256 / size の3つを揃えて更新すること。
constexpr const wchar_t* kZenzaiModelUrl =
    L"https://huggingface.co/Miwa-Keita/zenz-v3.1-small-gguf/resolve/"
    L"ddf6e44b2e05ab7ea9a3e31559c5e7948761365c/"
    L"ggml-model-Q5_K_M.gguf";
constexpr const char* kZenzaiModelSha256 =
    "4de930c06bef8c263aa1aa40684af206db4ce1b96375b3b8ed0ea508e0b14f6c";
constexpr ULONGLONG kZenzaiModelSize = 73871968;
constexpr const wchar_t* kZenzaiModelFileName = L"ggml-model-Q5_K_M.gguf";
constexpr DWORD kDownloadBufferSize = 65536;  // 64KB buffer

// Log message to MSI log
void LogMessageToMsi(MSIHANDLE hInstall, const wchar_t* message) {
  PMSIHANDLE hRecord = MsiCreateRecord(1);
  if (hRecord) {
    MsiRecordSetStringW(hRecord, 0, message);
    MsiProcessMessage(hInstall, INSTALLMESSAGE_INFO, hRecord);
  }
}

// Create directory recursively
bool CreateDirectoryRecursiveForModel(const std::wstring& path) {
  DWORD attrs = GetFileAttributesW(path.c_str());
  if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY)) {
    return true;  // Directory exists
  }
  int result = SHCreateDirectoryExW(nullptr, path.c_str(), nullptr);
  return (result == ERROR_SUCCESS || result == ERROR_ALREADY_EXISTS);
}

// Download file with progress reporting
bool DownloadModelFile(MSIHANDLE hInstall, const wchar_t* url,
                       const wchar_t* destPath) {
  LogMessageToMsi(hInstall, L"Starting Zenzai model download...");

  HINTERNET hInternet = InternetOpenW(
      L"MozcInstaller/1.0",
      INTERNET_OPEN_TYPE_PRECONFIG,
      nullptr, nullptr, 0);

  if (!hInternet) {
    LogMessageToMsi(hInstall, L"Failed to initialize WinINet");
    return false;
  }

  HINTERNET hUrl = InternetOpenUrlW(
      hInternet, url, nullptr, 0,
      INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE, 0);

  if (!hUrl) {
    LogMessageToMsi(hInstall, L"Failed to open URL");
    InternetCloseHandle(hInternet);
    return false;
  }

  // HTTPステータスを検証する。これがないと 404/503 のHTMLエラーページが
  // モデルファイルとして保存され、以後 ZenzaiModelExists() を素通りしてしまう。
  DWORD statusCode = 0;
  DWORD statusSize = sizeof(statusCode);
  if (!HttpQueryInfoW(hUrl,
                      HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER,
                      &statusCode, &statusSize, nullptr) ||
      statusCode != 200) {
    wchar_t msg[128];
    swprintf_s(msg, L"Unexpected HTTP status: %lu", statusCode);
    LogMessageToMsi(hInstall, msg);
    InternetCloseHandle(hUrl);
    InternetCloseHandle(hInternet);
    return false;
  }

  // Content-Length（取得できれば）を完了判定に使う
  DWORD contentLength = 0;
  DWORD lengthSize = sizeof(contentLength);
  if (!HttpQueryInfoW(hUrl,
                      HTTP_QUERY_CONTENT_LENGTH | HTTP_QUERY_FLAG_NUMBER,
                      &contentLength, &lengthSize, nullptr)) {
    contentLength = 0;  // チャンク転送等で不明な場合
  }

  // Create output file
  HANDLE hFile = CreateFileW(
      destPath, GENERIC_WRITE, 0, nullptr,
      CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);

  if (hFile == INVALID_HANDLE_VALUE) {
    LogMessageToMsi(hInstall, L"Failed to create output file");
    InternetCloseHandle(hUrl);
    InternetCloseHandle(hInternet);
    return false;
  }

  // SHA256 ハッシュ計算の準備 (CNG)
  BCRYPT_ALG_HANDLE hAlg = nullptr;
  BCRYPT_HASH_HANDLE hHash = nullptr;
  bool hashOk =
      NT_SUCCESS(BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM,
                                             nullptr, 0)) &&
      NT_SUCCESS(BCryptCreateHash(hAlg, &hHash, nullptr, 0, nullptr, 0, 0));
  if (!hashOk) {
    LogMessageToMsi(hInstall, L"Failed to initialize SHA256 (BCrypt)");
    if (hAlg) BCryptCloseAlgorithmProvider(hAlg, 0);
    CloseHandle(hFile);
    DeleteFileW(destPath);
    InternetCloseHandle(hUrl);
    InternetCloseHandle(hInternet);
    return false;
  }

  // Download
  BYTE buffer[kDownloadBufferSize];
  DWORD bytesRead = 0;
  ULONGLONG totalRead = 0;
  bool readOk = true;
  BYTE magic[4] = {0};

  for (;;) {
    if (!InternetReadFile(hUrl, buffer, kDownloadBufferSize, &bytesRead)) {
      // 通信エラー。EOF (bytesRead==0で成功) と区別する
      wchar_t msg[128];
      swprintf_s(msg, L"InternetReadFile failed: error %lu", GetLastError());
      LogMessageToMsi(hInstall, msg);
      readOk = false;
      break;
    }
    if (bytesRead == 0) {
      break;  // EOF
    }
    if (totalRead < 4) {
      // 先頭4バイトを GGUF マジック検証用に保存
      for (DWORD i = 0; i < bytesRead && totalRead + i < 4; ++i) {
        magic[totalRead + i] = buffer[i];
      }
    }
    if (!NT_SUCCESS(BCryptHashData(hHash, buffer, bytesRead, 0))) {
      LogMessageToMsi(hInstall, L"SHA256 update failed");
      readOk = false;
      break;
    }
    DWORD bytesWritten = 0;
    if (!WriteFile(hFile, buffer, bytesRead, &bytesWritten, nullptr) ||
        bytesWritten != bytesRead) {
      LogMessageToMsi(hInstall, L"Failed to write to file");
      readOk = false;
      break;
    }
    totalRead += bytesRead;
  }

  // SHA256 を確定して期待値と照合
  BYTE hashBytes[32] = {0};
  bool sha256Ok = false;
  if (NT_SUCCESS(BCryptFinishHash(hHash, hashBytes, sizeof(hashBytes), 0))) {
    char hex[65] = {0};
    for (int i = 0; i < 32; ++i) {
      sprintf_s(hex + i * 2, 3, "%02x", hashBytes[i]);
    }
    sha256Ok = (strcmp(hex, kZenzaiModelSha256) == 0);
  }
  BCryptDestroyHash(hHash);
  BCryptCloseAlgorithmProvider(hAlg, 0);

  CloseHandle(hFile);
  InternetCloseHandle(hUrl);
  InternetCloseHandle(hInternet);

  // 完全性検証: 読み取りエラー / サイズ不一致 / GGUFマジック不一致 /
  // SHA256不一致なら切り詰め・改竄ファイルを残さない
  // （残すと壊れたモデルが「存在する」扱いになる）
  const bool sizeOk = (totalRead == kZenzaiModelSize) &&
                      ((contentLength == 0) ||
                       (totalRead == static_cast<ULONGLONG>(contentLength)));
  const bool magicOk = (totalRead >= 4 && magic[0] == 'G' && magic[1] == 'G' &&
                        magic[2] == 'U' && magic[3] == 'F');
  if (!readOk || !sizeOk || !magicOk || !sha256Ok) {
    wchar_t msg[256];
    swprintf_s(msg,
               L"Download verification failed (readOk=%d sizeOk=%d magicOk=%d "
               L"sha256Ok=%d total=%llu expected=%llu) - deleting file",
               readOk ? 1 : 0, sizeOk ? 1 : 0, magicOk ? 1 : 0,
               sha256Ok ? 1 : 0, totalRead, kZenzaiModelSize);
    LogMessageToMsi(hInstall, msg);
    DeleteFileW(destPath);
    return false;
  }

  wchar_t msg[256];
  swprintf_s(msg, L"Model download completed: %llu bytes", totalRead);
  LogMessageToMsi(hInstall, msg);

  return true;
}
}  // namespace

// [Return='ignore']
// Download Zenzai AI model during installation
UINT __stdcall DownloadZenzaiModel(MSIHANDLE msi_handle) {
  DEBUG_BREAK_FOR_DEBUGGER();
  LogMessageToMsi(msi_handle, L"DownloadZenzaiModel: Starting custom action");

  // Get installation directory from CustomActionData
  const std::wstring installDir = GetProperty(msi_handle, L"CustomActionData");
  if (installDir.empty()) {
    LogMessageToMsi(msi_handle,
                    L"DownloadZenzaiModel: Failed to get install directory");
    // Don't fail the installation, just skip model download
    return ERROR_SUCCESS;
  }

  LogMessageToMsi(msi_handle, installDir.c_str());

  // Create models directory
  std::wstring modelsDir = installDir;
  if (!modelsDir.empty() && modelsDir.back() != L'\\') {
    modelsDir += L'\\';
  }
  modelsDir += L"models";

  if (!CreateDirectoryRecursiveForModel(modelsDir)) {
    LogMessageToMsi(msi_handle,
                    L"DownloadZenzaiModel: Failed to create models directory");
    return ERROR_SUCCESS;  // Don't fail installation
  }

  // Download model
  std::wstring modelPath = modelsDir + L"\\" + kZenzaiModelFileName;

  // Check if model already exists
  if (GetFileAttributesW(modelPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
    LogMessageToMsi(msi_handle,
                    L"DownloadZenzaiModel: Model already exists, skipping");
    return ERROR_SUCCESS;
  }

  // Attempt download
  if (!DownloadModelFile(msi_handle, kZenzaiModelUrl, modelPath.c_str())) {
    LogMessageToMsi(msi_handle,
                    L"DownloadZenzaiModel: Model download failed (non-fatal)");
    // Show message to user but don't fail installation
    PMSIHANDLE hRecord = MsiCreateRecord(1);
    if (hRecord) {
      MsiRecordSetStringW(hRecord, 0,
          L"Zenzai AI model download failed. "
          L"You can download it manually later from the Mozc settings.");
      MsiProcessMessage(msi_handle, INSTALLMESSAGE_WARNING, hRecord);
    }
  } else {
    LogMessageToMsi(msi_handle,
                    L"DownloadZenzaiModel: Model download succeeded");
  }

  return ERROR_SUCCESS;
}

// Save install folder for DownloadZenzaiModel deferred action
UINT __stdcall SaveDownloadZenzaiModelData(MSIHANDLE msi_handle) {
  DEBUG_BREAK_FOR_DEBUGGER();
  const std::wstring installFolder = GetProperty(msi_handle, L"INSTALLFOLDER");
  if (!SetProperty(msi_handle, L"DownloadZenzaiModel", installFolder)) {
    LOG_ERROR_FOR_OMAHA();
    return ERROR_INSTALL_FAILURE;
  }
  return ERROR_SUCCESS;
}
