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

// Qt component of configure dialog for Mozc
#include "gui/config_dialog/config_dialog.h"

#include <QComboBox>
#include <QHeaderView>
#include <QMessageBox>
#include <QSignalBlocker>
#include <QTableWidget>
#include <algorithm>
#include <cstdint>
#include <istream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/strings/string_view.h"
#include "base/config_file_stream.h"
#include "base/port.h"
#include "base/run_level.h"
#include "client/client.h"
#include "config/config_handler.h"
#include "converter/engine_config.h"
#include "gui/base/stats_config_util.h"
#include "gui/base/util.h"
#include "gui/config_dialog/keymap_editor.h"
#include "gui/config_dialog/roman_table_editor.h"
#include "gui/config_dialog/zenzai_gpu_devices.h"
#include "protocol/config.pb.h"
#include "session/keymap.h"

#if defined(__ANDROID__) || defined(__wasm__)
#error "This platform is not supported."
#endif  // __ANDROID__ || __wasm__

#ifdef _WIN32
// clang-format off
#include <windows.h>
#include <QGuiApplication>
// clang-format on

#include "gui/base/win_util.h"
#include "win32/tip/tip_passthrough_key.h"
#endif  // _WIN32

#ifdef __APPLE__
#include "base/mac/mac_util.h"
#endif  // __APPLE__

namespace {
template <typename T>
void Connect(const QList<T*>& objects, const char* signal,
             const QObject* receiver, const char* slot) {
  for (typename QList<T*>::const_iterator itr = objects.begin();
       itr != objects.end(); ++itr) {
    QObject::connect(*itr, signal, receiver, slot);
  }
}
}  // namespace

namespace mozc {
namespace gui {

// Qt Style sheet for the config dialog.
// https://doc.qt.io/qt-6/stylesheet-reference.html
constexpr absl::string_view kQss = R"(
QFrame[class="setting-group-layout"] {
  padding: 0em 1em;
}
QFrame[class="setting-group-header"] {
}
QFrame[class="setting-group-line"] {
}
)";

ConfigDialog::ConfigDialog()
    : client_(client::ClientFactory::NewClient()),
      initial_preedit_method_(0),
      initial_use_keyboard_to_change_preedit_method_(false),
      initial_use_mode_indicator_(true) {
  setupUi(this);
  setStyleSheet(QString::fromUtf8(kQss.data(), kQss.size()));

  passthroughImeOffTable->horizontalHeader()->setSectionResizeMode(
      0, QHeaderView::ResizeToContents);
  passthroughImeOffTable->horizontalHeader()->setSectionResizeMode(
      1, QHeaderView::ResizeToContents);
  passthroughImeOffTable->horizontalHeader()->setSectionResizeMode(
      2, QHeaderView::ResizeToContents);
  passthroughImeOffTable->horizontalHeader()->setSectionResizeMode(
      3, QHeaderView::Stretch);
  passthroughImeOffTable->verticalHeader()->setVisible(false);

  // Remove the context help button (question mark button) from the window.
  Qt::WindowFlags flags = windowFlags();
  flags &= ~Qt::WindowContextHelpButtonHint;
  setWindowFlags(flags);

  setWindowModality(Qt::NonModal);

  if constexpr (port::IsWindows()) {
    miscStartupWidget->setVisible(false);
  } else {
    zenzaiEnabledWidget->setVisible(false);
    typoCorrectionCheckBox->setVisible(false);
    idleResuggestCheckBox->setVisible(false);
    typoCorrectionUseAiCheckBox->setVisible(false);
    if constexpr (port::IsAppleBase()) {
      miscDefaultIMEWidget->setVisible(false);
      miscAdministrationWidget->setVisible(false);
      setWindowTitle(tr("%1 Preferences").arg(GuiUtil::ProductName()));
    } else if constexpr (port::IsLinuxBase()) {
      miscDefaultIMEWidget->setVisible(false);
      miscAdministrationWidget->setVisible(false);
      miscStartupWidget->setVisible(false);
    }
  }

#ifdef NDEBUG
  // disable logging options
  miscLoggingWidget->setVisible(false);

  if constexpr (port::IsLinuxBase()) {
    // The last "misc" tab has no valid configs on Linux
    constexpr int kMiscTabIndex = 6;
    configDialogTabWidget->removeTab(kMiscTabIndex);
  }
#endif  // NDEBUG

  suggestionsSizeSpinBox->setRange(1, 9);

  punctuationsSettingComboBox->addItem(QString::fromUtf8("、。"));
  punctuationsSettingComboBox->addItem(QString::fromUtf8("，．"));
  punctuationsSettingComboBox->addItem(QString::fromUtf8("、．"));
  punctuationsSettingComboBox->addItem(QString::fromUtf8("，。"));

  symbolsSettingComboBox->addItem(QString::fromUtf8("「」・"));
  symbolsSettingComboBox->addItem(QString::fromUtf8("[]／"));
  symbolsSettingComboBox->addItem(QString::fromUtf8("「」／"));
  symbolsSettingComboBox->addItem(QString::fromUtf8("[]・"));

  keymapSettingComboBox->addItem(tr("Custom keymap"));
  keymapSettingComboBox->addItem(tr("ATOK"));
  keymapSettingComboBox->addItem(tr("MS-IME"));
  keymapSettingComboBox->addItem(tr("Kotoeri"));

  keymapname_sessionkeymap_map_[tr("ATOK")] = config::Config::ATOK;
  keymapname_sessionkeymap_map_[tr("MS-IME")] = config::Config::MSIME;
  keymapname_sessionkeymap_map_[tr("Kotoeri")] = config::Config::KOTOERI;

  inputModeComboBox->addItem(tr("Romaji"));
  inputModeComboBox->addItem(tr("Kana"));
  if constexpr (port::IsWindows()) {
    // These options changing the preedit method by a hot key are only
    // supported by Windows.
    inputModeComboBox->addItem(tr("Romaji (switchable)"));
    inputModeComboBox->addItem(tr("Kana (switchable)"));
  }

  spaceCharacterFormComboBox->addItem(tr("Follow input mode"));
  spaceCharacterFormComboBox->addItem(tr("Fullwidth"));
  spaceCharacterFormComboBox->addItem(tr("Halfwidth"));

  selectionShortcutModeComboBox->addItem(tr("No shortcut"));
  selectionShortcutModeComboBox->addItem(tr("1 -- 9"));
  selectionShortcutModeComboBox->addItem(tr("A -- L"));

  historyLearningLevelComboBox->addItem(tr("Yes"));
  historyLearningLevelComboBox->addItem(tr("Yes (don't record new data)"));
  historyLearningLevelComboBox->addItem(tr("No"));

  shiftKeyModeSwitchComboBox->addItem(tr("Off"));
  shiftKeyModeSwitchComboBox->addItem(tr("Alphanumeric"));
  shiftKeyModeSwitchComboBox->addItem(tr("Katakana"));

  numpadCharacterFormComboBox->addItem(tr("Follow input mode"));
  numpadCharacterFormComboBox->addItem(tr("Fullwidth"));
  numpadCharacterFormComboBox->addItem(tr("Halfwidth"));
  numpadCharacterFormComboBox->addItem(tr("Direct input"));

  verboseLevelComboBox->addItem(tr("0"));
  verboseLevelComboBox->addItem(tr("1"));
  verboseLevelComboBox->addItem(tr("2"));

  yenSignComboBox->addItem(tr("Yen Sign ¥"));
  yenSignComboBox->addItem(tr("Backslash \\"));

  if constexpr (!port::IsAppleBase()) {
    // On Windows/Linux, yenSignCombBox can be hidden.
    yenSignLabel->hide();
    yenSignComboBox->hide();
    // On Windows/Linux, useJapaneseLayout checkbox should be invisible.
    useJapaneseLayout->hide();
  }

  if constexpr (!port::IsWindows()) {
    // Mode indicator is available only on Windows.
    useModeIndicator->hide();
  }

  // Reset texts explicitly for translations.
  configDialogButtonBox->button(QDialogButtonBox::Ok)->setText(tr("  Ok  "));
  configDialogButtonBox->button(QDialogButtonBox::Cancel)
      ->setText(tr("Cancel"));
  configDialogButtonBox->button(QDialogButtonBox::Apply)->setText(tr("Apply"));

  // signal/slot
  QObject::connect(configDialogButtonBox, SIGNAL(clicked(QAbstractButton*)),
                   this, SLOT(clicked(QAbstractButton*)));
  QObject::connect(clearUserHistoryButton, SIGNAL(clicked()), this,
                   SLOT(ClearUserHistory()));
  QObject::connect(editUserDictionaryButton, SIGNAL(clicked()), this,
                   SLOT(EditUserDictionary()));
  QObject::connect(editKeymapButton, SIGNAL(clicked()), this,
                   SLOT(EditKeymap()));
  QObject::connect(resetToDefaultsButton, SIGNAL(clicked()), this,
                   SLOT(ResetToDefaults()));
  QObject::connect(editRomanTableButton, SIGNAL(clicked()), this,
                   SLOT(EditRomanTable()));
  QObject::connect(inputModeComboBox, SIGNAL(currentIndexChanged(int)), this,
                   SLOT(SelectInputModeSetting(int)));
  QObject::connect(useAutoConversion, SIGNAL(stateChanged(int)), this,
                   SLOT(SelectAutoConversionSetting(int)));
  QObject::connect(historySuggestCheckBox, SIGNAL(stateChanged(int)), this,
                   SLOT(SelectSuggestionSetting(int)));
  QObject::connect(dictionarySuggestCheckBox, SIGNAL(stateChanged(int)), this,
                   SLOT(SelectSuggestionSetting(int)));
  QObject::connect(realtimeConversionCheckBox, SIGNAL(stateChanged(int)), this,
                   SLOT(SelectSuggestionSetting(int)));
  QObject::connect(launchAdministrationDialogButton, SIGNAL(clicked()), this,
                   SLOT(LaunchAdministrationDialog()));
  QObject::connect(launchAdministrationDialogButtonForUsageStats,
                   SIGNAL(clicked()), this, SLOT(LaunchAdministrationDialog()));
  QObject::connect(passthroughImeOffTable, &QTableWidget::itemChanged, this,
                   &ConfigDialog::EnableApplyButton);
  QObject::connect(passthroughImeOffAddButton, &QPushButton::clicked, this,
                   [this]() {
                     AddPassthroughImeOffRow(false, false, false, QString());
                     passthroughImeOffTable->setCurrentCell(
                         passthroughImeOffTable->rowCount() - 1, 3);
                   });
  QObject::connect(passthroughImeOffRemoveButton, &QPushButton::clicked, this,
                   [this]() {
                     const int row = passthroughImeOffTable->currentRow();
                     if (row >= 0) {
                       passthroughImeOffTable->removeRow(row);
                     }
                   });

  QObject::connect(zenzaiUseGpuCheckBox, &QCheckBox::toggled,
                   zenzaiGpuDeviceComboBox, &QWidget::setEnabled);
  QObject::connect(zenzaiUseGpuCheckBox, &QCheckBox::toggled,
                   zenzaiGpuDeviceLabel, &QWidget::setEnabled);
  QObject::connect(zenzaiUseGpuCheckBox, &QCheckBox::toggled, this,
                   [this](bool checked) {
                     if (checked && !zenzai_gpu_devices_loaded_) {
                       const QString selected_value =
                           zenzaiGpuDeviceComboBox->currentData().toString();
                       zenzai_gpu_devices_ = EnumerateZenzaiGpuDevices();
                       zenzai_gpu_devices_loaded_ = true;
                       PopulateZenzaiGpuDeviceComboBox(selected_value);
                     }
                   });
  QObject::connect(zenzaiGpuDeviceComboBox, &QComboBox::currentIndexChanged,
                   this, &ConfigDialog::EnableApplyButton);
  QObject::connect(zenzaiGpuDeviceComboBox, &QComboBox::editTextChanged, this,
                   &ConfigDialog::EnableApplyButton);

  // Event handlers to enable 'Apply' button.
  Connect(findChildren<QPushButton*>(), SIGNAL(clicked()), this,
          SLOT(EnableApplyButton()));
  Connect(findChildren<QCheckBox*>(), SIGNAL(clicked()), this,
          SLOT(EnableApplyButton()));
  Connect(findChildren<QComboBox*>(), SIGNAL(activated(int)), this,
          SLOT(EnableApplyButton()));
  Connect(findChildren<QSpinBox*>(), SIGNAL(editingFinished()), this,
          SLOT(EnableApplyButton()));
  // 'Apply' button is disabled on launching.
  configDialogButtonBox->button(QDialogButtonBox::Apply)->setEnabled(false);

  // When clicking these messages, CheckBoxs corresponding
  // to them should be toggled.
  // We cannot use connect/slot as QLabel doesn't define
  // clicked slot by default.
  usageStatsMessage->installEventFilter(this);
  incognitoModeMessage->installEventFilter(this);

  if constexpr (!port::IsWindows()) {
    checkDefaultCheckBox->setVisible(false);
    checkDefaultLine->setVisible(false);
    checkDefaultLabel->setVisible(false);
  }

  if constexpr (port::IsWindows()) {
    launchAdministrationDialogButton->setEnabled(true);
    // if the current application is not elevated by UAC,
    // add a shield icon
    if (!mozc::RunLevel::IsElevatedByUAC()) {
      const QIcon& vista_shield_icon =
          QApplication::style()->standardIcon(QStyle::SP_VistaShield);
      launchAdministrationDialogButton->setIcon(vista_shield_icon);
      launchAdministrationDialogButtonForUsageStats->setIcon(vista_shield_icon);
    }

    usageStatsCheckBox->setDisabled(true);
    usageStatsCheckBox->setVisible(false);
    usageStatsMessage->setDisabled(true);
    usageStatsMessage->setVisible(false);
  } else {
    launchAdministrationDialogButton->setEnabled(false);
    launchAdministrationDialogButton->setVisible(false);
    launchAdministrationDialogButtonForUsageStats->setEnabled(false);
    launchAdministrationDialogButtonForUsageStats->setVisible(false);
    administrationLine->setVisible(false);
    administrationLabel->setVisible(false);
    dictionaryPreloadingAndUACLabel->setVisible(false);
  }

  if constexpr (port::IsLinuxBase()) {
    // On Linux, disable all fields for UsageStats
    usageStatsLabel->setEnabled(false);
    usageStatsLabel->setVisible(false);
    usageStatsLine->setEnabled(false);
    usageStatsLine->setVisible(false);
    usageStatsMessage->setEnabled(false);
    usageStatsMessage->setVisible(false);
    usageStatsCheckBox->setEnabled(false);
    usageStatsCheckBox->setVisible(false);
  }

  GuiUtil::ReplaceWidgetLabels(this);

  Reload();

#ifdef _WIN32
  IMEHotKeyDisabledCheckBox->setChecked(WinUtil::GetIMEHotKeyDisabled());
#else   // _WIN32
  IMEHotKeyDisabledCheckBox->setVisible(false);
#endif  // _WIN32

  if constexpr (port::IsChannelDev()) {
    usageStatsCheckBox->setEnabled(false);
  }
}

bool ConfigDialog::SetConfig(const config::Config& config) {
  if (!client_->CheckVersionOrRestartServer()) {
    LOG(ERROR) << "CheckVersionOrRestartServer failed";
    return false;
  }

  if (!client_->SetConfig(config)) {
    LOG(ERROR) << "SetConfig failed";
    return false;
  }

  return true;
}

bool ConfigDialog::GetConfig(config::Config* config) {
  if (!client_->CheckVersionOrRestartServer()) {
    LOG(ERROR) << "CheckVersionOrRestartServer failed";
    return false;
  }

  if (!client_->GetConfig(config)) {
    LOG(ERROR) << "GetConfig failed";
    return false;
  }

  return true;
}

void ConfigDialog::Reload() {
  config::Config config;
  if (!GetConfig(&config)) {
    QMessageBox::critical(this, windowTitle(),
                          tr("Failed to get current config values."));
  }
  ConvertFromProto(config);
  LoadMyimeSettings();

  SelectAutoConversionSetting(static_cast<int>(config.use_auto_conversion()));

  initial_preedit_method_ = static_cast<int>(config.preedit_method());
  initial_use_keyboard_to_change_preedit_method_ =
      config.use_keyboard_to_change_preedit_method();
  initial_use_mode_indicator_ = config.use_mode_indicator();
}

bool ConfigDialog::Update() {
#ifdef _WIN32
  if (!ValidatePassthroughImeOffFields()) {
    return false;
  }
#endif  // _WIN32

  config::Config config;
  ConvertToProto(&config);

  if (config.session_keymap() == config::Config::CUSTOM &&
      config.custom_keymap_table().empty()) {
    QMessageBox::warning(this, windowTitle(),
                         tr("The current custom keymap table is empty. "
                            "When custom keymap is selected, "
                            "you must customize it."));
    return false;
  }

  if constexpr (port::IsWindows()) {
    if ((initial_preedit_method_ !=
         static_cast<int>(config.preedit_method())) ||
        (initial_use_keyboard_to_change_preedit_method_ !=
         config.use_keyboard_to_change_preedit_method())) {
      QMessageBox::information(this, windowTitle(),
                               tr("Romaji/Kana setting is enabled from"
                                  " new applications."));
      initial_preedit_method_ = static_cast<int>(config.preedit_method());
      initial_use_keyboard_to_change_preedit_method_ =
          config.use_keyboard_to_change_preedit_method();
    }
  }

  if constexpr (port::IsWindows()) {
    if (initial_use_mode_indicator_ != config.use_mode_indicator()) {
      QMessageBox::information(this, windowTitle(),
                               tr("Input mode indicator setting is enabled from"
                                  " new applications."));
      initial_use_mode_indicator_ = config.use_mode_indicator();
    }
  }

  if (!SetConfig(config)) {
    QMessageBox::critical(this, windowTitle(), tr("Failed to update config"));
  }

  if (!GetZenzaiEnabledCheckBox()) {
    QMessageBox::critical(this, windowTitle(),
                          tr("Failed to update Zenzai setting"));
    return false;
  }
  if (!GetZenzaiUseGpuCheckBox()) {
    QMessageBox::critical(this, windowTitle(),
                          tr("Failed to update Zenzai GPU setting"));
    return false;
  }
  if (!GetZenzaiGpuDeviceField()) {
    QMessageBox::critical(this, windowTitle(),
                          tr("Failed to update Zenzai GPU device setting"));
    return false;
  }
  if (!GetTypoCorrectionCheckBox()) {
    QMessageBox::critical(this, windowTitle(),
                          tr("Failed to update typo correction setting"));
    return false;
  }
  if (!GetIdleResuggestCheckBox()) {
    QMessageBox::critical(this, windowTitle(),
                          tr("Failed to update idle resuggest setting"));
    return false;
  }
  if (!GetTypoCorrectionUseAiCheckBox()) {
    QMessageBox::critical(this, windowTitle(),
                          tr("Failed to update typo correction AI setting"));
    return false;
  }
  if (!GetPassthroughImeOffFields()) {
    QMessageBox::critical(
        this, windowTitle(),
        tr("Failed to update passthrough IME-off keys setting"));
    return false;
  }

#ifdef _WIN32
  if (!WinUtil::SetIMEHotKeyDisabled(IMEHotKeyDisabledCheckBox->isChecked())) {
    // Do not show any dialog here, since this operation will not fail
    // in almost all cases.
    // TODO(taku): better to show dialog?
    LOG(ERROR) << "Failed to update IME HotKey status";
  }
#endif  // _WIN32

#ifdef __APPLE__
  if (startupCheckBox->isChecked()) {
    if (!MacUtil::CheckPrelauncherLoginItemStatus()) {
      MacUtil::AddPrelauncherLoginItem();
    }
  } else {
    if (MacUtil::CheckPrelauncherLoginItemStatus()) {
      MacUtil::RemovePrelauncherLoginItem();
    }
  }
#endif  // __APPLE__

  return true;
}

void ConfigDialog::SetSendStatsCheckBox() {
  // On windows, usage_stats flag is managed by
  // administration_dialog. http://b/2889759
  if constexpr (!port::IsWindows()) {
    const bool val = StatsConfigUtil::IsEnabled();
    usageStatsCheckBox->setChecked(val);
  }
}

void ConfigDialog::GetSendStatsCheckBox() const {
  // On windows, usage_stats flag is managed by
  // administration_dialog. http://b/2889759
  if constexpr (!port::IsWindows()) {
    const bool val = usageStatsCheckBox->isChecked();
    StatsConfigUtil::SetEnabled(val);
  }
}

void ConfigDialog::LoadMyimeSettings() {
  SetZenzaiEnabledCheckBox(IsZenzaiUserEnabled());
  SetZenzaiUseGpuCheckBox(IsZenzaiGpuEnabled());
  SetTypoCorrectionCheckBox(IsTypoCorrectionEnabled());
  SetIdleResuggestCheckBox(IsIdleResuggestEnabled());
  SetTypoCorrectionUseAiCheckBox(IsTypoCorrectionUseAiEnabled());
  SetZenzaiGpuDeviceField(GetZenzaiGpuDevice());
  SetPassthroughImeOffFields(GetPassthroughImeOffKeys());
}

void ConfigDialog::ResetMyimeSettingsToDefaults() {
  SetZenzaiEnabledCheckBox(kDefaultZenzaiEnabled);
  SetZenzaiUseGpuCheckBox(kDefaultZenzaiUseGpu);
  SetTypoCorrectionCheckBox(kDefaultTypoCorrectionEnabled);
  SetIdleResuggestCheckBox(kDefaultIdleResuggest);
  SetTypoCorrectionUseAiCheckBox(kDefaultTypoCorrectionUseAi);
  SetZenzaiGpuDeviceField("");
  SetPassthroughImeOffFields(L"");
}

void ConfigDialog::SetZenzaiEnabledCheckBox(bool enabled) {
  zenzaiEnabledCheckBox->setChecked(enabled);
}

void ConfigDialog::SetZenzaiUseGpuCheckBox(bool enabled) {
  zenzaiUseGpuCheckBox->setChecked(enabled);
}

void ConfigDialog::SetZenzaiGpuDeviceField(const std::string& value) {
  const bool enabled = zenzaiUseGpuCheckBox->isChecked();
  if (enabled && !zenzai_gpu_devices_loaded_) {
    zenzai_gpu_devices_ = EnumerateZenzaiGpuDevices();
    zenzai_gpu_devices_loaded_ = true;
  }
  PopulateZenzaiGpuDeviceComboBox(QString::fromUtf8(value.c_str()));
  zenzaiGpuDeviceComboBox->setEnabled(enabled);
  zenzaiGpuDeviceLabel->setEnabled(enabled);
}

void ConfigDialog::PopulateZenzaiGpuDeviceComboBox(
    const QString& selected_value) {
  const QSignalBlocker blocker(zenzaiGpuDeviceComboBox);
  zenzaiGpuDeviceComboBox->clear();
  zenzaiGpuDeviceComboBox->setEditable(false);
  zenzaiGpuDeviceComboBox->setToolTip(QString());
  if (!zenzai_gpu_devices_loaded_) {
    zenzaiGpuDeviceComboBox->addItem(
        selected_value.isEmpty() ? QStringLiteral("All GPUs") : selected_value,
        selected_value);
    return;
  }
  if (!zenzai_gpu_devices_) {
    zenzaiGpuDeviceComboBox->setEditable(true);
    zenzaiGpuDeviceComboBox->setEditText(selected_value);
    zenzaiGpuDeviceComboBox->setToolTip(QStringLiteral(
        "GPUs could not be detected; the name is not validated."));
    return;
  }
  zenzaiGpuDeviceComboBox->addItem(QStringLiteral("All GPUs"), QString());
  const auto& devices = *zenzai_gpu_devices_;
  for (size_t i = 0; i < devices.size(); ++i) {
    zenzaiGpuDeviceComboBox->addItem(
        QStringLiteral("%1 (%2)")
            .arg(QString::fromUtf8(devices[i].description.c_str()),
                 QString::fromUtf8(devices[i].name.c_str())),
        QString::fromUtf8(ZenzaiGpuSelectorFor(devices, i).c_str()));
  }
  if (selected_value.isEmpty()) {
    zenzaiGpuDeviceComboBox->setCurrentIndex(0);
  } else if (const auto index =
                 ResolveZenzaiGpuSelector(devices, selected_value.toStdString())) {
    zenzaiGpuDeviceComboBox->setCurrentIndex(static_cast<int>(*index) + 1);
  } else {
    zenzaiGpuDeviceComboBox->addItem(
        QStringLiteral("Not found: %1").arg(selected_value), selected_value);
    zenzaiGpuDeviceComboBox->setCurrentIndex(
        zenzaiGpuDeviceComboBox->count() - 1);
  }
}

void ConfigDialog::SetTypoCorrectionCheckBox(bool enabled) {
  typoCorrectionCheckBox->setChecked(enabled);
}

void ConfigDialog::SetIdleResuggestCheckBox(bool enabled) {
  idleResuggestCheckBox->setChecked(enabled);
}

void ConfigDialog::SetTypoCorrectionUseAiCheckBox(bool enabled) {
  typoCorrectionUseAiCheckBox->setChecked(enabled);
}

void ConfigDialog::SetPassthroughImeOffFields(const std::wstring& value) {
#ifdef _WIN32
  const QSignalBlocker blocker(passthroughImeOffTable);
  passthroughImeOffTable->setRowCount(0);
  const std::vector<win32::tsf::PassthroughKey> keys =
      win32::tsf::ParsePassthroughKeys(value);
  for (const win32::tsf::PassthroughKey& key : keys) {
    const wchar_t display_key = static_cast<wchar_t>(key.vk);
    AddPassthroughImeOffRow(
        key.ctrl, key.alt, key.shift,
        QString::fromWCharArray(&display_key, 1));
  }
#endif  // _WIN32
}

void ConfigDialog::AddPassthroughImeOffRow(bool ctrl, bool alt, bool shift,
                                           const QString& key) {
  const int row = passthroughImeOffTable->rowCount();
  passthroughImeOffTable->insertRow(row);
  const bool modifiers[] = {ctrl, alt, shift};
  for (int column = 0; column < 3; ++column) {
    auto* item = new QTableWidgetItem;
    item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable |
                   Qt::ItemIsUserCheckable);
    item->setCheckState(modifiers[column] ? Qt::Checked : Qt::Unchecked);
    passthroughImeOffTable->setItem(row, column, item);
  }
  passthroughImeOffTable->setItem(row, 3, new QTableWidgetItem(key));
}

bool ConfigDialog::ValidatePassthroughImeOffFields() {
#ifdef _WIN32
  for (int row = 0; row < passthroughImeOffTable->rowCount(); ++row) {
    const bool ctrl = passthroughImeOffTable->item(row, 0)->checkState() ==
                      Qt::Checked;
    const bool alt = passthroughImeOffTable->item(row, 1)->checkState() ==
                     Qt::Checked;
    const bool shift = passthroughImeOffTable->item(row, 2)->checkState() ==
                       Qt::Checked;
    const QString key = passthroughImeOffTable->item(row, 3)->text().trimmed();
    if (!ctrl && !alt && !shift && key.isEmpty()) {
      continue;
    }

    win32::tsf::PassthroughKeyEntryError error;
    if (win32::tsf::ValidatePassthroughKeyEntry(
            ctrl, alt, shift, key.toStdWString(), &error)) {
      continue;
    }
    const QString message = error.no_modifier
                                ? tr("Row %1: select at least one modifier "
                                     "(Ctrl / Alt / Shift).")
                                      .arg(row + 1)
                                : tr("Row %1: key must be a single letter or "
                                     "digit.")
                                      .arg(row + 1);
    QMessageBox::warning(this, windowTitle(), message);
    return false;
  }
#endif  // _WIN32
  return true;
}

std::wstring ConfigDialog::BuildPassthroughImeOffKeys() const {
  std::wstring keys;
#ifdef _WIN32
  for (int row = 0; row < passthroughImeOffTable->rowCount(); ++row) {
    const bool ctrl = passthroughImeOffTable->item(row, 0)->checkState() ==
                      Qt::Checked;
    const bool alt = passthroughImeOffTable->item(row, 1)->checkState() ==
                     Qt::Checked;
    const bool shift = passthroughImeOffTable->item(row, 2)->checkState() ==
                       Qt::Checked;
    const QString key = passthroughImeOffTable->item(row, 3)->text().trimmed();
    if (!ctrl && !alt && !shift && key.isEmpty()) {
      continue;
    }
    if (!keys.empty()) {
      keys.push_back(L' ');
    }
    keys.append(win32::tsf::FormatPassthroughKey(
        ctrl, alt, shift, key.toStdWString()));
  }
#endif  // _WIN32
  return keys;
}

bool ConfigDialog::GetZenzaiEnabledCheckBox() const {
#ifdef _WIN32
  HKEY hKey;
  LONG result = RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Mozc", 0,
                                nullptr, 0, KEY_SET_VALUE, nullptr, &hKey,
                                nullptr);
  if (result != ERROR_SUCCESS) {
    LOG(ERROR) << "RegCreateKeyExW(Software\\Mozc) failed: " << result;
    return false;
  }

  const DWORD enabled_value = zenzaiEnabledCheckBox->isChecked() ? 1 : 0;
  result = RegSetValueExW(hKey, L"ZenzaiEnabled", 0, REG_DWORD,
                          reinterpret_cast<const BYTE *>(&enabled_value),
                          sizeof(enabled_value));
  RegCloseKey(hKey);
  if (result != ERROR_SUCCESS) {
    LOG(ERROR) << "RegSetValueExW(ZenzaiEnabled) failed: " << result;
    return false;
  }
#endif  // _WIN32
  return true;
}

bool ConfigDialog::GetZenzaiUseGpuCheckBox() const {
#ifdef _WIN32
  HKEY hKey;
  LONG result = RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Mozc", 0,
                                nullptr, 0, KEY_SET_VALUE, nullptr, &hKey,
                                nullptr);
  if (result != ERROR_SUCCESS) {
    LOG(ERROR) << "RegCreateKeyExW(Software\\Mozc) failed: " << result;
    return false;
  }

  const DWORD enabled_value = zenzaiUseGpuCheckBox->isChecked() ? 1 : 0;
  result = RegSetValueExW(hKey, L"ZenzaiUseGpu", 0, REG_DWORD,
                          reinterpret_cast<const BYTE *>(&enabled_value),
                          sizeof(enabled_value));
  RegCloseKey(hKey);
  if (result != ERROR_SUCCESS) {
    LOG(ERROR) << "RegSetValueExW(ZenzaiUseGpu) failed: " << result;
    return false;
  }
#endif  // _WIN32
  return true;
}

bool ConfigDialog::GetZenzaiGpuDeviceField() const {
#ifdef _WIN32
  HKEY key;
  LONG result = RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Mozc", 0,
                               nullptr, 0, KEY_SET_VALUE, nullptr, &key,
                               nullptr);
  if (result != ERROR_SUCCESS) {
    LOG(ERROR) << "RegCreateKeyExW(Software\\Mozc) failed: " << result;
    return false;
  }
  const std::wstring value =
      (zenzaiGpuDeviceComboBox->isEditable()
           ? zenzaiGpuDeviceComboBox->currentText().trimmed()
           : zenzaiGpuDeviceComboBox->currentData().toString())
          .toStdWString();
  if (value.empty()) {
    result = RegDeleteValueW(key, L"ZenzaiGpuDevice");
    if (result == ERROR_FILE_NOT_FOUND) {
      result = ERROR_SUCCESS;
    }
  } else {
    result = RegSetValueExW(
        key, L"ZenzaiGpuDevice", 0, REG_SZ,
        reinterpret_cast<const BYTE*>(value.c_str()),
        static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
  }
  RegCloseKey(key);
  if (result != ERROR_SUCCESS) {
    LOG(ERROR) << "Writing ZenzaiGpuDevice failed: " << result;
    return false;
  }
#endif  // _WIN32
  return true;
}

bool ConfigDialog::GetTypoCorrectionCheckBox() const {
#ifdef _WIN32
  HKEY hKey;
  LONG result = RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Mozc", 0,
                                nullptr, 0, KEY_SET_VALUE, nullptr, &hKey,
                                nullptr);
  if (result != ERROR_SUCCESS) {
    LOG(ERROR) << "RegCreateKeyExW(Software\\Mozc) failed: " << result;
    return false;
  }

  const DWORD enabled_value = typoCorrectionCheckBox->isChecked() ? 1 : 0;
  result = RegSetValueExW(hKey, L"TypoCorrectionEnabled", 0, REG_DWORD,
                          reinterpret_cast<const BYTE *>(&enabled_value),
                          sizeof(enabled_value));
  RegCloseKey(hKey);
  if (result != ERROR_SUCCESS) {
    LOG(ERROR) << "RegSetValueExW(TypoCorrectionEnabled) failed: " << result;
    return false;
  }
#endif  // _WIN32
  return true;
}

bool ConfigDialog::GetIdleResuggestCheckBox() const {
#ifdef _WIN32
  HKEY hKey;
  LONG result = RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Mozc", 0,
                                nullptr, 0, KEY_SET_VALUE, nullptr, &hKey,
                                nullptr);
  if (result != ERROR_SUCCESS) {
    LOG(ERROR) << "RegCreateKeyExW(Software\\Mozc) failed: " << result;
    return false;
  }

  const DWORD enabled_value = idleResuggestCheckBox->isChecked() ? 1 : 0;
  result = RegSetValueExW(hKey, L"IdleResuggest", 0, REG_DWORD,
                          reinterpret_cast<const BYTE *>(&enabled_value),
                          sizeof(enabled_value));
  RegCloseKey(hKey);
  if (result != ERROR_SUCCESS) {
    LOG(ERROR) << "RegSetValueExW(IdleResuggest) failed: " << result;
    return false;
  }
#endif  // _WIN32
  return true;
}

bool ConfigDialog::GetTypoCorrectionUseAiCheckBox() const {
#ifdef _WIN32
  HKEY hKey;
  LONG result = RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Mozc", 0,
                                nullptr, 0, KEY_SET_VALUE, nullptr, &hKey,
                                nullptr);
  if (result != ERROR_SUCCESS) {
    LOG(ERROR) << "RegCreateKeyExW(Software\\Mozc) failed: " << result;
    return false;
  }

  const DWORD enabled_value = typoCorrectionUseAiCheckBox->isChecked() ? 1 : 0;
  result = RegSetValueExW(hKey, L"TypoCorrectionUseAi", 0, REG_DWORD,
                          reinterpret_cast<const BYTE *>(&enabled_value),
                          sizeof(enabled_value));
  RegCloseKey(hKey);
  if (result != ERROR_SUCCESS) {
    LOG(ERROR) << "RegSetValueExW(TypoCorrectionUseAi) failed: " << result;
    return false;
  }
#endif  // _WIN32
  return true;
}

bool ConfigDialog::GetPassthroughImeOffFields() const {
#ifdef _WIN32
  HKEY hKey;
  LONG result = RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Mozc", 0,
                                nullptr, 0, KEY_SET_VALUE, nullptr, &hKey,
                                nullptr);
  if (result != ERROR_SUCCESS) {
    LOG(ERROR) << "RegCreateKeyExW(Software\\Mozc) failed: " << result;
    return false;
  }

  const std::wstring keys = BuildPassthroughImeOffKeys();
  result = RegSetValueExW(
      hKey, L"PassthroughImeOffKeys", 0, REG_SZ,
      reinterpret_cast<const BYTE *>(keys.c_str()),
      static_cast<DWORD>((keys.size() + 1) * sizeof(wchar_t)));
  RegCloseKey(hKey);
  if (result != ERROR_SUCCESS) {
    LOG(ERROR) << "RegSetValueExW(PassthroughImeOffKeys) failed: " << result;
    return false;
  }
#endif  // _WIN32
  return true;
}

#define SET_COMBOBOX(combobox, enumname, field)                    \
  do {                                                             \
    (combobox)->setCurrentIndex(static_cast<int>(config.field())); \
  } while (0)

#define SET_CHECKBOX(checkbox, field)       \
  do {                                      \
    (checkbox)->setChecked(config.field()); \
  } while (0)

#define GET_COMBOBOX(combobox, enumname, field)                              \
  do {                                                                       \
    config->set_##field(                                                     \
        static_cast<config::Config_##enumname>((combobox)->currentIndex())); \
  } while (0)

#define GET_CHECKBOX(checkbox, field)             \
  do {                                            \
    config->set_##field((checkbox)->isChecked()); \
  } while (0)

namespace {
static constexpr int kPreeditMethodSize = 2;

void SetComboboxForPreeditMethod(const config::Config& config,
                                 QComboBox* combobox) {
  int index = static_cast<int>(config.preedit_method());
  if constexpr (port::IsWindows()) {
    if (config.use_keyboard_to_change_preedit_method()) {
      index += kPreeditMethodSize;
    }
  }
  combobox->setCurrentIndex(index);
}

void GetComboboxForPreeditMethod(const QComboBox* combobox,
                                 config::Config* config) {
  int index = combobox->currentIndex();
  if (index >= kPreeditMethodSize) {
    // |use_keyboard_to_change_preedit_method| should be true and
    // |index| should be adjusted to smaller than kPreeditMethodSize.
    config->set_preedit_method(
        static_cast<config::Config_PreeditMethod>(index - kPreeditMethodSize));
    config->set_use_keyboard_to_change_preedit_method(true);
  } else {
    config->set_preedit_method(
        static_cast<config::Config_PreeditMethod>(index));
    config->set_use_keyboard_to_change_preedit_method(false);
  }
}
}  // namespace

// TODO(taku)
// Actually ConvertFromProto and ConvertToProto are almost the same.
// The difference only SET_ and GET_. We would like to unify the twos.
void ConfigDialog::ConvertFromProto(const config::Config& config) {
  base_config_ = config;
  // tab1
  SetComboboxForPreeditMethod(config, inputModeComboBox);
  SET_COMBOBOX(punctuationsSettingComboBox, PunctuationMethod,
               punctuation_method);
  SET_COMBOBOX(symbolsSettingComboBox, SymbolMethod, symbol_method);
  SET_COMBOBOX(spaceCharacterFormComboBox, FundamentalCharacterForm,
               space_character_form);
  SET_COMBOBOX(selectionShortcutModeComboBox, SelectionShortcut,
               selection_shortcut);
  SET_COMBOBOX(numpadCharacterFormComboBox, NumpadCharacterForm,
               numpad_character_form);
  SET_COMBOBOX(keymapSettingComboBox, SessionKeymap, session_keymap);

  custom_keymap_table_ = config.custom_keymap_table();
  custom_roman_table_ = config.custom_roman_table();

  // tab2
  SET_COMBOBOX(historyLearningLevelComboBox, HistoryLearningLevel,
               history_learning_level);
  SET_CHECKBOX(singleKanjiConversionCheckBox, use_single_kanji_conversion);
  SET_CHECKBOX(symbolConversionCheckBox, use_symbol_conversion);
  SET_CHECKBOX(emoticonConversionCheckBox, use_emoticon_conversion);
  SET_CHECKBOX(dateConversionCheckBox, use_date_conversion);
  SET_CHECKBOX(emojiConversionCheckBox, use_emoji_conversion);
  SET_CHECKBOX(numberConversionCheckBox, use_number_conversion);
  SET_CHECKBOX(calculatorCheckBox, use_calculator);
  SET_CHECKBOX(t13nConversionCheckBox, use_t13n_conversion);
  SET_CHECKBOX(zipcodeConversionCheckBox, use_zip_code_conversion);
  SET_CHECKBOX(spellingCorrectionCheckBox, use_spelling_correction);

  // InfoListConfig
  localUsageDictionaryCheckBox->setChecked(
      config.information_list_config().use_local_usage_dictionary());

  // tab3
  SET_CHECKBOX(autoSwitchCompositionMode, auto_switch_composition_mode);

  SET_CHECKBOX(useAutoConversion, use_auto_conversion);
  kutenCheckBox->setChecked(config.auto_conversion_key() &
                            config::Config::AUTO_CONVERSION_KUTEN);
  toutenCheckBox->setChecked(config.auto_conversion_key() &
                             config::Config::AUTO_CONVERSION_TOUTEN);
  questionMarkCheckBox->setChecked(
      config.auto_conversion_key() &
      config::Config::AUTO_CONVERSION_QUESTION_MARK);
  exclamationMarkCheckBox->setChecked(
      config.auto_conversion_key() &
      config::Config::AUTO_CONVERSION_EXCLAMATION_MARK);

  SET_COMBOBOX(shiftKeyModeSwitchComboBox, ShiftKeyModeSwitch,
               shift_key_mode_switch);

  SET_CHECKBOX(useJapaneseLayout, use_japanese_layout);

  SET_CHECKBOX(useModeIndicator, use_mode_indicator);

  // tab4
  SET_CHECKBOX(historySuggestCheckBox, use_history_suggest);
  SET_CHECKBOX(dictionarySuggestCheckBox, use_dictionary_suggest);
  SET_CHECKBOX(realtimeConversionCheckBox, use_realtime_conversion);

  suggestionsSizeSpinBox->setValue(
      std::clamp<int>(config.suggestions_size(), 1, 9));

  // tab5
  SetSendStatsCheckBox();
  SET_CHECKBOX(incognitoModeCheckBox, incognito_mode);
  SET_CHECKBOX(presentationModeCheckBox, presentation_mode);

  // tab6
  SET_COMBOBOX(verboseLevelComboBox, int, verbose_level);
  SET_CHECKBOX(checkDefaultCheckBox, check_default);
  SET_COMBOBOX(yenSignComboBox, YenSignCharacter, yen_sign_character);

  characterFormEditor->Load(config);

#ifdef __APPLE__
  startupCheckBox->setChecked(MacUtil::CheckPrelauncherLoginItemStatus());
#endif  // __APPLE__
}

void ConfigDialog::ConvertToProto(config::Config* config) const {
  *config = base_config_;

  // tab1
  GetComboboxForPreeditMethod(inputModeComboBox, config);
  GET_COMBOBOX(punctuationsSettingComboBox, PunctuationMethod,
               punctuation_method);
  GET_COMBOBOX(symbolsSettingComboBox, SymbolMethod, symbol_method);
  GET_COMBOBOX(spaceCharacterFormComboBox, FundamentalCharacterForm,
               space_character_form);
  GET_COMBOBOX(selectionShortcutModeComboBox, SelectionShortcut,
               selection_shortcut);
  GET_COMBOBOX(numpadCharacterFormComboBox, NumpadCharacterForm,
               numpad_character_form);
  GET_COMBOBOX(keymapSettingComboBox, SessionKeymap, session_keymap);

  config->set_custom_keymap_table(custom_keymap_table_);

  config->clear_custom_roman_table();
  if (!custom_roman_table_.empty()) {
    config->set_custom_roman_table(custom_roman_table_);
  }

  // tab2
  GET_COMBOBOX(historyLearningLevelComboBox, HistoryLearningLevel,
               history_learning_level);
  GET_CHECKBOX(singleKanjiConversionCheckBox, use_single_kanji_conversion);
  GET_CHECKBOX(symbolConversionCheckBox, use_symbol_conversion);
  GET_CHECKBOX(emoticonConversionCheckBox, use_emoticon_conversion);
  GET_CHECKBOX(dateConversionCheckBox, use_date_conversion);
  GET_CHECKBOX(emojiConversionCheckBox, use_emoji_conversion);
  GET_CHECKBOX(numberConversionCheckBox, use_number_conversion);
  GET_CHECKBOX(calculatorCheckBox, use_calculator);
  GET_CHECKBOX(t13nConversionCheckBox, use_t13n_conversion);
  GET_CHECKBOX(zipcodeConversionCheckBox, use_zip_code_conversion);
  GET_CHECKBOX(spellingCorrectionCheckBox, use_spelling_correction);

  // InformationListConfig
  config->mutable_information_list_config()->set_use_local_usage_dictionary(
      localUsageDictionaryCheckBox->isChecked());

  // tab3
  GET_CHECKBOX(autoSwitchCompositionMode, auto_switch_composition_mode);

  GET_CHECKBOX(useAutoConversion, use_auto_conversion);

  GET_CHECKBOX(useJapaneseLayout, use_japanese_layout);

  GET_CHECKBOX(useModeIndicator, use_mode_indicator);

  uint32_t auto_conversion_key = 0;
  if (kutenCheckBox->isChecked()) {
    auto_conversion_key |= config::Config::AUTO_CONVERSION_KUTEN;
  }
  if (toutenCheckBox->isChecked()) {
    auto_conversion_key |= config::Config::AUTO_CONVERSION_TOUTEN;
  }
  if (questionMarkCheckBox->isChecked()) {
    auto_conversion_key |= config::Config::AUTO_CONVERSION_QUESTION_MARK;
  }
  if (exclamationMarkCheckBox->isChecked()) {
    auto_conversion_key |= config::Config::AUTO_CONVERSION_EXCLAMATION_MARK;
  }
  config->set_auto_conversion_key(auto_conversion_key);

  GET_COMBOBOX(shiftKeyModeSwitchComboBox, ShiftKeyModeSwitch,
               shift_key_mode_switch);

  // tab4
  GET_CHECKBOX(historySuggestCheckBox, use_history_suggest);
  GET_CHECKBOX(dictionarySuggestCheckBox, use_dictionary_suggest);
  GET_CHECKBOX(realtimeConversionCheckBox, use_realtime_conversion);

  config->set_suggestions_size(
      static_cast<uint32_t>(suggestionsSizeSpinBox->value()));

  // tab5
  GetSendStatsCheckBox();
  GET_CHECKBOX(incognitoModeCheckBox, incognito_mode);
  GET_CHECKBOX(presentationModeCheckBox, presentation_mode);

  // tab6
  config->set_verbose_level(verboseLevelComboBox->currentIndex());
  GET_CHECKBOX(checkDefaultCheckBox, check_default);
  GET_COMBOBOX(yenSignComboBox, YenSignCharacter, yen_sign_character);

  characterFormEditor->Save(config);
}

#undef SET_COMBOBOX
#undef SET_CHECKBOX
#undef GET_COMBOBOX
#undef GET_CHECKBOX

void ConfigDialog::clicked(QAbstractButton* button) {
  switch (configDialogButtonBox->buttonRole(button)) {
    case QDialogButtonBox::AcceptRole:
      if (Update()) {
        QWidget::close();
      }
      break;
    case QDialogButtonBox::ApplyRole:
      Update();
      break;
    case QDialogButtonBox::RejectRole:
      QWidget::close();
      break;
    default:
      break;
  }
}

void ConfigDialog::ClearUserHistory() {
  if (QMessageBox::Ok !=
      QMessageBox::question(
          this, windowTitle(), tr("Do you want to clear all history data?"),
          QMessageBox::Ok | QMessageBox::Cancel, QMessageBox::Cancel)) {
    return;
  }

  client_->CheckVersionOrRestartServer();

  if (!client_->ClearUserHistory() || !client_->ClearUserPrediction()) {
    QMessageBox::critical(this, windowTitle(),
                          tr("%1 Converter is not running. "
                             "Settings were not saved.")
                              .arg(GuiUtil::ProductName()));
  }
}

void ConfigDialog::EditUserDictionary() {
  client_->LaunchTool("dictionary_tool", "");
}

void ConfigDialog::EditKeymap() {
  std::string current_keymap_table = "";
  const QString keymap_name = keymapSettingComboBox->currentText();
  const std::map<QString, config::Config::SessionKeymap>::const_iterator itr =
      keymapname_sessionkeymap_map_.find(keymap_name);
  if (itr != keymapname_sessionkeymap_map_.end()) {
    // Load from predefined mapping file.
    const char* keymap_file =
        keymap::KeyMapManager::GetKeyMapFileName(itr->second);
    std::unique_ptr<std::istream> ifs(
        ConfigFileStream::LegacyOpen(keymap_file));
    CHECK(ifs.get() != nullptr);  // should never happen
    std::stringstream buffer;
    buffer << ifs->rdbuf();
    current_keymap_table = buffer.str();
  } else {
    current_keymap_table = custom_keymap_table_;
  }
  std::string output;
  if (gui::KeyMapEditorDialog::Show(this, current_keymap_table, &output)) {
    custom_keymap_table_ = output;
    // set keymapSettingComboBox to "Custom keymap"
    keymapSettingComboBox->setCurrentIndex(0);
  }
}

void ConfigDialog::EditRomanTable() {
  std::string output;
  if (gui::RomanTableEditorDialog::Show(this, custom_roman_table_, &output)) {
    custom_roman_table_ = output;
  }
}

void ConfigDialog::SelectInputModeSetting(int index) {
  // enable "EDIT" button if roman mode is selected
  editRomanTableButton->setEnabled((index == 0));
}

void ConfigDialog::SelectAutoConversionSetting(int state) {
  kutenCheckBox->setEnabled(static_cast<bool>(state));
  toutenCheckBox->setEnabled(static_cast<bool>(state));
  questionMarkCheckBox->setEnabled(static_cast<bool>(state));
  exclamationMarkCheckBox->setEnabled(static_cast<bool>(state));
}

void ConfigDialog::SelectSuggestionSetting(int state) {
  if (historySuggestCheckBox->isChecked() ||
      dictionarySuggestCheckBox->isChecked() ||
      realtimeConversionCheckBox->isChecked()) {
    presentationModeCheckBox->setEnabled(true);
  } else {
    presentationModeCheckBox->setEnabled(false);
  }
}

void ConfigDialog::ResetToDefaults() {
  const QString message =
      tr("When you reset %1 settings, any changes "
         "you've made will be reverted to the default settings. "
         "Do you want to reset settings? "
         "The following items are not reset with this operation.\n"
         " - Personalization data\n"
         " - Input history\n"
         " - Usage statistics and crash reports\n"
         " - Administrator settings")
          .arg(GuiUtil::ProductName());
  if (QMessageBox::Ok ==
      QMessageBox::question(this, windowTitle(), message,
                            QMessageBox::Ok | QMessageBox::Cancel,
                            QMessageBox::Cancel)) {
    // TODO(taku): remove the dependency to config::ConfigHandler
    // nice to have GET_DEFAULT_CONFIG command
    ConvertFromProto(config::ConfigHandler::DefaultConfig());
    ResetMyimeSettingsToDefaults();
  }
}

void ConfigDialog::LaunchAdministrationDialog() {
  if constexpr (port::IsWindows()) {
    client_->LaunchTool("administration_dialog", "");
  }
}

void ConfigDialog::EnableApplyButton() {
  configDialogButtonBox->button(QDialogButtonBox::Apply)->setEnabled(true);
}

// Catch MouseButtonRelease event to toggle the CheckBoxes
bool ConfigDialog::eventFilter(QObject* obj, QEvent* event) {
  if (event->type() == QEvent::MouseButtonRelease) {
    if (obj == usageStatsMessage) {
      if constexpr (!port::IsChannelDev()) {
        usageStatsCheckBox->toggle();
      }
    } else if (obj == incognitoModeMessage) {
      incognitoModeCheckBox->toggle();
    }
  }
  return QObject::eventFilter(obj, event);
}

}  // namespace gui
}  // namespace mozc
