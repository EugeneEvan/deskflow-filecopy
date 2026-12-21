/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 - 2026 Deskflow Developers
 * SPDX-FileCopyrightText: (C) 2012 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2008 Volker Lanz <vl@fidra.de>
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once
#include <QDialog>

#include "gui/WindowsLoginStartup.h"
#include "gui/config/ServerConfig.h"
#include "gui/core/FullControlManager.h"

class SettingsDialogButtonBox;

namespace Ui {
class SettingsDialog;
}

class SettingsDialog : public QDialog
{
  Q_OBJECT

public:
  SettingsDialog(
      QWidget *parent, const ServerConfig &serverConfig,
      deskflow::gui::WindowsLoginStartup loginStartup = deskflow::gui::WindowsLoginStartup::current()
  );
  ~SettingsDialog() override;
  void selectFileTransferTab();
  bool requiresCoreRestart() const
  {
    return m_coreRestartRequired;
  }
  bool activeCertificateRegenerated() const
  {
    return m_activeCertificateRegenerated;
  }
  void setFullControlManager(deskflow::gui::FullControlManager *manager);

Q_SIGNALS:
  void requestRemoveAllSettings();
  void requestFullControlAction(deskflow::gui::FullControlManager::Action action);

protected:
  void changeEvent(QEvent *e) override;

private:
  void initConnections();
  void regenCertificates();
  void browseCertificatePath();
  void browseLogPath();
  void setLogToFile(bool logToFile);
  void accept() override;
  bool isClientMode() const;
  void updateTlsControls();
  void updateTlsControlsEnabled();
  void resetAllSettings();
  void updateText();
  void updateCacheCleanupHint();
  void manageFileCache();
  void updateFullControl();
  void requestFullControl(deskflow::gui::FullControlManager::Action action);

  /// @brief Load all settings.
  void loadFromConfig();

  /// @brief Updates the key length value based on the loaded file.
  void updateKeyLengthOnFile(const QString &path);

  /// @brief Enables controls when they should be.
  void updateControls();

  /// @brief update if the log level warning is shown
  void logLevelChanged();

  bool coreSettingsModified() const;

  /**
   * @brief isModified
   * @return true when any client settings in the gui do not match the stored settings values.
   */
  bool isModified() const;

  /**
   * @brief isDefault
   * @return true if all client settings match the default values
   */
  bool isDefault() const;

  /**
   * @brief Set the gui values to the defalut values for all client settings
   */
  void resetToDefault();

  /**
   * @brief setButtonBoxEnabledButtons
   * Enable / Disable the button box buttons based on the state of the gui
   */
  void setButtonBoxEnabledButtons() const;

  bool m_coreRestartRequired = false;
  bool m_activeCertificateRegenerated = false;
  QString m_cachePath;
  int m_cacheLimitGiB = 20;
  deskflow::gui::WindowsLoginStartup m_loginStartup;
  deskflow::gui::WindowsLoginStartup::State m_loginStartupState = deskflow::gui::WindowsLoginStartup::State::Disabled;
  std::unique_ptr<Ui::SettingsDialog> ui;
  const ServerConfig &m_serverConfig;
  SettingsDialogButtonBox *m_buttonBox = nullptr;
  deskflow::gui::FullControlManager *m_fullControl = nullptr;
};
