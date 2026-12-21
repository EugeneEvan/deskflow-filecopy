/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 - 2026 Deskflow Developers
 * SPDX-FileCopyrightText: (C) 2012 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2008 Volker Lanz <vl@fidra.de>
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "SettingsDialog.h"
#include "FileTransferCacheDialog.h"
#include "common/FileTransferCache.h"
#include "common/LogLevel.h"
#include "common/PlatformInfo.h"
#include "ui_SettingsDialog.h"

#include "common/I18N.h"
#include "common/Settings.h"
#include "gui/TlsUtility.h"
#include "gui/core/NetworkMonitor.h"
#include "gui/widgets/SettingsDialogButtonBox.h"
#include "net/SecureUtils.h"

#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QMessageBox>
#include <QScreen>

#include <exception>
#include <utility>

using namespace deskflow::gui;

SettingsDialog::SettingsDialog(QWidget *parent, const ServerConfig &serverConfig, WindowsLoginStartup loginStartup)
    : QDialog(parent),
      m_loginStartup(std::move(loginStartup)),
      ui{std::make_unique<Ui::SettingsDialog>()},
      m_serverConfig(serverConfig),
      m_buttonBox{new SettingsDialogButtonBox(this)}
{

  ui->setupUi(this);
  layout()->addWidget(m_buttonBox);
  ui->tabWidget->setTabVisible(ui->tabWidget->indexOf(ui->tabFileTransfer), deskflow::platform::isWindows());
  ui->tabWidget->setCurrentIndex(0);

  // these are enabled by the control next to them
  ui->lineCommandEnter->setEnabled(false);
  ui->lineCommandExit->setEnabled(false);

  // set up the language combo
  I18N::reDetectLanguages();
  ui->comboLanguage->addItems(I18N::detectedLanguages());
  ui->comboLanguage->setCurrentText(I18N::toNativeName(I18N::currentLanguage()));

  ui->comboCacheCleanup->setItemData(0, QStringLiteral("off"));
  ui->comboCacheCleanup->setItemData(1, QStringLiteral("daily"));
  ui->comboCacheCleanup->setItemData(2, QStringLiteral("weekly"));
  ui->comboCacheCleanup->setItemData(3, QStringLiteral("monthly"));
  connect(ui->comboCacheCleanup, &QComboBox::currentIndexChanged, this, &SettingsDialog::updateCacheCleanupHint);

  updateText();

  ui->btnClearAllSettings->setIcon(QIcon::fromTheme(QStringLiteral("edit-clear-all")));

  ui->comboTlsKeyLength->setItemIcon(0, QIcon::fromTheme(QStringLiteral("security-medium")));
  ui->comboTlsKeyLength->setItemIcon(1, QIcon::fromTheme(QIcon::ThemeIcon::SecurityHigh));
  ui->lblTlsCertInfo->setFixedSize(28, 28);

  ui->rbIconMono->setIcon(QIcon::fromTheme(QStringLiteral("%1-symbolic").arg(kRevFqdnName)));
  ui->rbIconColorful->setIcon(QIcon::fromTheme(kRevFqdnName));

  // Windows uses the fixed black pointer for both the taskbar and tray.
  if (deskflow::platform::isWindows()) {
    ui->lblTrayIconStyle->hide();
    ui->rbIconMono->hide();
    ui->rbIconColorful->hide();
  }

  // force the first tab, since qt creator sets the active tab as the last one
  // the developer was looking at, and it's easy to accidentally save that.
  ui->tabWidget->setCurrentIndex(0);

  // Populate the list of IP addresses
  const auto validAddresses = NetworkMonitor::validAddresses();
  for (const auto &address : validAddresses) {
    QString ipString = address;
    if (ui->comboInterface->findText(ipString) == -1) {
      ui->comboInterface->addItem(ipString, ipString);
    }
  }

  if (const auto interface = Settings::value(Settings::Core::Interface).toString();
      !interface.isEmpty() && (ui->comboInterface->findData(interface) == -1)) {
    ui->comboInterface->addItem(interface, interface);
  }

  loadFromConfig();
  logLevelChanged();

  setSizeGripEnabled(true);
  if (const auto currentScreen = screen())
    resize(size().boundedTo(currentScreen->availableGeometry().size() - QSize(32, 48)));
  setWindowFlags((windowFlags() | Qt::CustomizeWindowHint) & ~Qt::WindowMinMaxButtonsHint);

  setButtonBoxEnabledButtons();
  initConnections();
  updateFullControl();
}

void SettingsDialog::selectFileTransferTab()
{
  if (deskflow::platform::isWindows())
    ui->tabWidget->setCurrentWidget(ui->tabFileTransfer);
}

void SettingsDialog::changeEvent(QEvent *e)
{
  QDialog::changeEvent(e);
  if (e->type() == QEvent::LanguageChange) {
    ui->retranslateUi(this);
    updateText();
    updateTlsControlsEnabled();
    if (QFile::exists(ui->lineTlsCertPath->text()))
      updateKeyLengthOnFile(ui->lineTlsCertPath->text());
  }
}

void SettingsDialog::initConnections()
{
  connect(ui->btnFullControlInstall, &QPushButton::clicked, this, [this] {
    requestFullControl(FullControlManager::Action::Install);
  });
  connect(ui->btnFullControlApply, &QPushButton::clicked, this, [this] {
    requestFullControl(FullControlManager::Action::Apply);
  });
  connect(ui->btnFullControlUninstall, &QPushButton::clicked, this, [this] {
    requestFullControl(FullControlManager::Action::Uninstall);
  });
  connect(ui->btnFileCache, &QPushButton::clicked, this, &SettingsDialog::manageFileCache);
  connect(m_buttonBox, &SettingsDialogButtonBox::accepted, this, &SettingsDialog::accept);
  connect(m_buttonBox, &SettingsDialogButtonBox::rejected, this, &QDialog::reject);
  connect(m_buttonBox, &SettingsDialogButtonBox::reset, this, &SettingsDialog::loadFromConfig);
  connect(m_buttonBox, &SettingsDialogButtonBox::restoreDefault, this, &SettingsDialog::resetToDefault);

  connect(ui->cbRunEnterCommand, &QCheckBox::toggled, ui->lineCommandEnter, &QLineEdit::setEnabled);
  connect(ui->cbRunExitCommand, &QCheckBox::toggled, ui->lineCommandExit, &QLineEdit::setEnabled);

  connect(ui->groupSecurity, &QGroupBox::toggled, this, &SettingsDialog::updateTlsControlsEnabled);
  connect(ui->groupService, &QGroupBox::toggled, this, &SettingsDialog::updateControls);
  connect(ui->btnClearAllSettings, &QPushButton::clicked, this, &SettingsDialog::resetAllSettings);
  connect(ui->btnTlsRegenCert, &QPushButton::clicked, this, &SettingsDialog::regenCertificates);
  connect(ui->btnTlsCertPath, &QPushButton::clicked, this, &SettingsDialog::browseCertificatePath);
  connect(ui->btnBrowseLog, &QPushButton::clicked, this, &SettingsDialog::browseLogPath);
  connect(ui->groupLogToFile, &QGroupBox::toggled, this, &SettingsDialog::setLogToFile);
  connect(ui->comboLogLevel, &QComboBox::currentIndexChanged, this, &SettingsDialog::logLevelChanged);

  // Connect modifiable controls
  connect(ui->rbIconMono, &QRadioButton::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->sbPort, &QSpinBox::valueChanged, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->comboLogLevel, &QComboBox::currentIndexChanged, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->comboInterface, &QComboBox::currentIndexChanged, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->comboTlsKeyLength, &QComboBox::currentIndexChanged, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->comboLanguage, &QComboBox::currentIndexChanged, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->rbAutoHide, &QRadioButton::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->cbPreventSleep, &QCheckBox::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->cbFileTransfer, &QCheckBox::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->comboCacheCleanup, &QComboBox::currentIndexChanged, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->rbCloseToTray, &QRadioButton::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->cbElevateDaemon, &QCheckBox::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->cbAutoUpdate, &QCheckBox::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->cbStartAtLogin, &QCheckBox::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->cbGuiDebug, &QCheckBox::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->cbShowVersion, &QCheckBox::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->cbRequireClientCert, &QCheckBox::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->groupLogToFile, &QGroupBox::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->groupService, &QGroupBox::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->groupSecurity, &QGroupBox::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->lineLogFilename, &QLineEdit::textChanged, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->lineTlsCertPath, &QLineEdit::textChanged, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->cbRunEnterCommand, &QCheckBox::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->cbRunExitCommand, &QCheckBox::toggled, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->lineCommandEnter, &QLineEdit::textChanged, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(ui->lineCommandExit, &QLineEdit::textChanged, this, &SettingsDialog::setButtonBoxEnabledButtons);
  connect(Settings::instance(), &Settings::settingsWritableChanged, this, &SettingsDialog::updateControls);
}

void SettingsDialog::regenCertificates()
{
  if (!Settings::isWritable())
    return;

  // Regeneration is an explicit operation; use the staged values without saving unrelated preferences.
  const auto certificate = ui->lineTlsCertPath->text();
  const auto keyLength = ui->comboTlsKeyLength->currentText().toInt();
  const auto directory = QFileInfo(certificate).absoluteDir();
  if (certificate.isEmpty() || (!directory.exists() && !directory.mkpath(QStringLiteral(".")))) {
    QMessageBox::warning(this, tr("TLS Certificate"), tr("The certificate folder could not be created."));
    return;
  }
  try {
    deskflow::generatePemSelfSignedCert(certificate, keyLength);
  } catch (const std::exception &error) {
    qWarning() << "failed to regenerate TLS certificate:" << error.what();
    QMessageBox::warning(this, tr("TLS Certificate"), tr("The TLS certificate could not be regenerated."));
    return;
  }
  // Regenerating the current file changes the certificate without changing any setting.
  if (QFileInfo(certificate) == QFileInfo(Settings::value(Settings::Security::Certificate).toString())) {
    m_activeCertificateRegenerated = true;
    setButtonBoxEnabledButtons();
  }
  QMessageBox::information(this, tr("TLS Certificate Regenerated"), tr("TLS certificate regenerated successfully."));
  updateKeyLengthOnFile(certificate);
}

void SettingsDialog::browseCertificatePath()
{
  QString fileName = QFileDialog::getSaveFileName(
      this, tr("Select a TLS certificate to use..."), ui->lineTlsCertPath->text(), tr("Cert (*.pem)"), nullptr,
      QFileDialog::DontConfirmOverwrite
  );

  if (!fileName.isEmpty()) {
    ui->lineTlsCertPath->setText(fileName);

    if (QFile(fileName).exists()) {
      updateKeyLengthOnFile(fileName);
    } else {
      qDebug("no tls certificate file at: %s", qUtf8Printable(fileName));
    }
  }
}

void SettingsDialog::browseLogPath()
{
  QString fileName = QFileDialog::getSaveFileName(
      this, tr("Save log file to..."), ui->lineLogFilename->text(), tr("Logs (*.log *.txt)")
  );

  if (!fileName.isEmpty()) {
    ui->lineLogFilename->setText(fileName);
  }
}

void SettingsDialog::setLogToFile(bool logToFile)
{
  ui->widgetLogFilename->setEnabled(Settings::isWritable() && logToFile);
}

void SettingsDialog::resetAllSettings()
{
  auto result = QMessageBox::question(
      this, tr("%1 Clear Settings").arg(kAppName),
      tr("<p>Are you sure you want to clear all settings and restart %1?</p> <p>This action cannot be undone.</p>")
          .arg(kAppName)
  );
  if (result == QMessageBox::Yes)
    Q_EMIT requestRemoveAllSettings();
}

void SettingsDialog::updateText()
{
  updateFullControl();
  updateCacheCleanupHint();
  const auto logLevels = LogLevel::logLevelNames().count();
  const QStringList toolTips = {tr("Required messages"),        tr("Non-fatal errors"), tr("General warnings"),
                                tr("General events [Default]"), tr("Debug entries"),    tr("Verbose debug output")};
  if (ui->comboLogLevel->count() == 0) {
    const auto logLevelOptions = LogLevel::logLevelOptions();
    for (int i = 0; i < logLevels; i++) {
      ui->comboLogLevel->addItem(LogLevel::toString(i));
      ui->comboLogLevel->setItemData(i, logLevelOptions.at(i), Qt::UserRole);
      ui->comboLogLevel->setItemData(i, toolTips.at(i), Qt::ToolTipRole);
    }
  } else {
    for (int i = 0; i < logLevels; i++) {
      ui->comboLogLevel->setItemData(i, LogLevel::toString(i), Qt::DisplayRole);
      ui->comboLogLevel->setItemData(i, toolTips.at(i), Qt::ToolTipRole);
    }
  }
}

void SettingsDialog::updateCacheCleanupHint()
{
  const auto period = ui->comboCacheCleanup->currentData().toString();
  if (period == QStringLiteral("off")) {
    ui->lblCacheCleanupHint->setText(tr("Automatic cleanup is off. You can still clear the cache manually."));
    return;
  }

  QString retention;
  if (period == QStringLiteral("daily"))
    retention = tr("1 day");
  else if (period == QStringLiteral("weekly"))
    retention = tr("7 days");
  else if (period == QStringLiteral("monthly"))
    retention = tr("1 month");
  else {
    ui->lblCacheCleanupHint->clear();
    return;
  }
  ui->lblCacheCleanupHint->setText(
      tr("Keep files for %1. Skip active transfers and files on the clipboard.").arg(retention)
  );
}

void SettingsDialog::accept()
{
  if (m_fullControl && m_fullControl->busy())
    return;
  if (!Settings::isWritable())
    return;

  if (deskflow::platform::isWindows() &&
      (ui->cbStartAtLogin->isChecked() != (m_loginStartupState == WindowsLoginStartup::State::Enabled ||
                                           m_loginStartupState == WindowsLoginStartup::State::OtherInstallation) ||
       m_loginStartupState == WindowsLoginStartup::State::Stale ||
       m_loginStartupState == WindowsLoginStartup::State::OtherInstallation)) {
    QString error;
    if (!m_loginStartup.setEnabled(ui->cbStartAtLogin->isChecked(), &error)) {
      QMessageBox::warning(this, tr("Login startup"), error);
      return;
    }
  }

  // Compare effective values before saving. Writing an implicit default can also emit settingsChanged.
  m_coreRestartRequired = m_activeCertificateRegenerated || coreSettingsModified();
  const auto language = I18N::nativeTo639Name(ui->comboLanguage->currentText());
  Settings::setValue(Settings::Core::FileTransferCachePath, m_cachePath);
  Settings::setValue(Settings::Core::FileTransferCacheLimitGiB, m_cacheLimitGiB);
  if (ui->comboCacheCleanup->currentIndex() >= 0)
    Settings::setValue(Settings::Core::FileTransferCacheCleanup, ui->comboCacheCleanup->currentData());
  Settings::setValue(Settings::Core::Port, ui->sbPort->value());
  Settings::setValue(Settings::Core::Interface, ui->comboInterface->currentData());
  Settings::setValue(Settings::Log::Level, ui->comboLogLevel->currentData());
  Settings::setValue(Settings::Log::ToFile, ui->groupLogToFile->isChecked());
  Settings::setValue(Settings::Log::File, ui->lineLogFilename->text());
  Settings::setValue(Settings::Daemon::Elevate, ui->cbElevateDaemon->isChecked());
  Settings::setValue(Settings::Gui::Autohide, ui->rbAutoHide->isChecked());
  Settings::setValue(Settings::Gui::AutoUpdateCheck, ui->cbAutoUpdate->isChecked());
  Settings::setValue(Settings::Core::PreventSleep, ui->cbPreventSleep->isChecked());
  Settings::setValue(Settings::Core::FileTransferEnabled, ui->cbFileTransfer->isChecked());
  Settings::setValue(Settings::Security::Certificate, ui->lineTlsCertPath->text());
  Settings::setValue(Settings::Security::KeySize, ui->comboTlsKeyLength->currentText().toInt());
  Settings::setValue(Settings::Security::TlsEnabled, ui->groupSecurity->isChecked());
  Settings::setValue(Settings::Gui::CloseToTray, ui->rbCloseToTray->isChecked());
  Settings::setValue(Settings::Gui::SymbolicTrayIcon, ui->rbIconMono->isChecked());
  Settings::setValue(Settings::Security::CheckPeers, ui->cbRequireClientCert->isChecked());
  Settings::setValue(Settings::Core::Language, language);
  Settings::setValue(Settings::Log::GuiDebug, ui->cbGuiDebug->isChecked());
  Settings::setValue(Settings::Gui::ShowVersionInTitle, ui->cbShowVersion->isChecked());
  Settings::setValue(Settings::Core::EnableEnterCommand, ui->cbRunEnterCommand->isChecked());
  Settings::setValue(Settings::Core::EnableExitCommand, ui->cbRunExitCommand->isChecked());
  Settings::setValue(Settings::Core::ScreenEnterCommand, ui->lineCommandEnter->text());
  Settings::setValue(Settings::Core::ScreenExitCommand, ui->lineCommandExit->text());

  Settings::ProcessMode mode;
  if (ui->groupService->isChecked())
    mode = Settings::ProcessMode::Service;
  else
    mode = Settings::ProcessMode::Desktop;
  Settings::setValue(Settings::Core::ProcessMode, mode);
  I18N::setLanguage(language);

  QDialog::accept();
}

void SettingsDialog::loadFromConfig()
{
  if (deskflow::platform::isWindows()) {
    QString error;
    m_loginStartupState = m_loginStartup.state(&error);
    ui->cbStartAtLogin->setChecked(
        m_loginStartupState == WindowsLoginStartup::State::Enabled ||
        m_loginStartupState == WindowsLoginStartup::State::OtherInstallation
    );
    ui->cbStartAtLogin->setToolTip(error);
  }
  ui->cbStartAtLogin->setVisible(deskflow::platform::isWindows());
  m_cachePath = Settings::value(Settings::Core::FileTransferCachePath).toString();
  m_cacheLimitGiB = Settings::value(Settings::Core::FileTransferCacheLimitGiB).toInt();
  ui->comboCacheCleanup->setCurrentIndex(
      ui->comboCacheCleanup->findData(Settings::value(Settings::Core::FileTransferCacheCleanup))
  );
  ui->btnFileCache->setVisible(deskflow::platform::isWindows());
  const auto language = Settings::value(Settings::Core::Language).toString();
  ui->comboLanguage->setCurrentText(I18N::toNativeName(language.isEmpty() ? I18N::currentLanguage() : language));
  ui->sbPort->setValue(Settings::value(Settings::Core::Port).toInt());
  ui->comboLogLevel->setCurrentIndex(
      ui->comboLogLevel->findData(Settings::logLevelText(), Qt::UserRole, Qt::MatchFixedString)
  );
  ui->groupLogToFile->setChecked(Settings::value(Settings::Log::ToFile).toBool());
  ui->lineLogFilename->setText(Settings::value(Settings::Log::File).toString());
  ui->cbPreventSleep->setChecked(Settings::value(Settings::Core::PreventSleep).toBool());
  ui->cbFileTransfer->setChecked(Settings::value(Settings::Core::FileTransferEnabled).toBool());
  ui->cbFileTransfer->setVisible(deskflow::platform::isWindows());
  ui->lblFileTransferInfo->setVisible(deskflow::platform::isWindows());
  ui->cbElevateDaemon->setChecked(Settings::value(Settings::Daemon::Elevate).toBool());
  ui->cbAutoUpdate->setChecked(Settings::value(Settings::Gui::AutoUpdateCheck).toBool());
  ui->cbGuiDebug->setChecked(Settings::value(Settings::Log::GuiDebug).toBool());
  ui->cbShowVersion->setChecked(Settings::value(Settings::Gui::ShowVersionInTitle).toBool());
  ui->cbRunEnterCommand->setChecked(Settings::value(Settings::Core::EnableEnterCommand).toBool());
  ui->cbRunExitCommand->setChecked(Settings::value(Settings::Core::EnableExitCommand).toBool());
  ui->lineCommandEnter->setText(Settings::value(Settings::Core::ScreenEnterCommand).toString());
  ui->lineCommandExit->setText(Settings::value(Settings::Core::ScreenExitCommand).toString());

  const auto processMode = Settings::value(Settings::Core::ProcessMode).value<Settings::ProcessMode>();
  ui->groupService->setChecked(processMode == Settings::ProcessMode::Service);

  if (!deskflow::platform::isWindows())
    ui->groupService->setVisible(false);

  if (Settings::value(Settings::Gui::SymbolicTrayIcon).toBool())
    ui->rbIconMono->setChecked(true);
  else
    ui->rbIconColorful->setChecked(true);

  const auto autoHide = Settings::value(Settings::Gui::Autohide).toBool();
  ui->rbAutoHide->setChecked(autoHide);
  ui->rbShowOnStart->setChecked(!autoHide);

  const auto closeToTray = Settings::value(Settings::Gui::CloseToTray).toBool();
  ui->rbCloseToTray->setChecked(closeToTray);
  ui->rbExitOnClose->setChecked(!closeToTray);

  ui->lblDebugWarning->setVisible(
      Settings::value(Settings::Log::Level).toInt() > static_cast<int>(LogLevel::Level::Info)
  );

  const auto ip = Settings::value(Settings::Core::Interface).toString();
  ui->comboInterface->setCurrentIndex(qMax(0, ui->comboInterface->findData(ip)));

  qDebug() << "load from config done";

  updateTlsControls();
  updateControls();
  setButtonBoxEnabledButtons();
}

void SettingsDialog::updateTlsControls()
{
  const auto certificate = Settings::value(Settings::Security::Certificate).toString();
  if (QFile(certificate).exists()) {
    updateKeyLengthOnFile(certificate);
  }

  ui->comboTlsKeyLength->setCurrentText(Settings::value(Settings::Security::KeySize).toString());

  ui->lineTlsCertPath->setText(certificate);
  ui->cbRequireClientCert->setChecked(Settings::value(Settings::Security::CheckPeers).toBool());
  ui->groupSecurity->setChecked(TlsUtility::isEnabled());

  updateTlsControlsEnabled();
  updateFullControl();
}

void SettingsDialog::updateTlsControlsEnabled()
{
  const auto writable = Settings::isWritable();
  const auto tlsChecked = ui->groupSecurity->isChecked();

  ui->groupSecurity->setEnabled(writable);
  auto enabled = writable && tlsChecked;
  ui->lblTlsKeyLength->setEnabled(enabled);
  ui->comboTlsKeyLength->setEnabled(enabled);
  ui->lblTlsCert->setEnabled(enabled);
  ui->widgetTlsCert->setEnabled(enabled);
  ui->btnTlsRegenCert->setEnabled(enabled);
  ui->cbRequireClientCert->setEnabled(enabled && !isClientMode());
  // Preserve the user's preference when TLS is toggled; the core enforces both prerequisites.
  ui->cbFileTransfer->setEnabled(writable && deskflow::platform::isWindows());
  if (!tlsChecked) {
    ui->lblFileTransferInfo->setText(tr("File copy is unavailable: enable TLS encryption on both computers."));
  } else if (!isClientMode() && !Settings::value(Settings::Server::EnableClipboard).toBool()) {
    ui->lblFileTransferInfo->setText(
        tr("File copy is unavailable: enable clipboard sharing in the server configuration.")
    );
  } else {
    ui->lblFileTransferInfo->setText(
        tr("Enable file copy and TLS on both computers, and clipboard sharing on the server. Files are cached first; "
           "press Ctrl+V in the destination folder when ready.")
    );
  }
}

bool SettingsDialog::isClientMode() const
{
  return Settings::value(Settings::Core::CoreMode) == Settings::CoreMode::Client;
}

void SettingsDialog::updateKeyLengthOnFile(const QString &path)
{
  if (!QFile(path).exists()) {
    qCritical("tls certificate file not found: %s", qUtf8Printable(path));
    return;
  }

  auto length = TlsUtility::getCertKeyLength(path);
  auto labelIcon = QPixmap(QIcon::fromTheme(QIcon::ThemeIcon::SecurityLow).pixmap(24, 24));
  if (length == 2048)
    labelIcon = QPixmap(QIcon::fromTheme(QStringLiteral("security-medium")).pixmap(24, 24));
  if (length == 4096)
    labelIcon = QPixmap(QIcon::fromTheme(QIcon::ThemeIcon::SecurityHigh).pixmap(24, 24));

  ui->lblTlsCertInfo->setPixmap(labelIcon);
  ui->lblTlsCertInfo->setToolTip(tr("Key length: %1 bits").arg(QString::number(length)));
}

void SettingsDialog::updateControls()
{
  const bool writable = Settings::isWritable();
  const bool serviceChecked = ui->groupService->isChecked();
  const bool logToFile = ui->groupLogToFile->isChecked();
  ui->btnFileCache->setEnabled(writable);
  ui->comboCacheCleanup->setEnabled(writable && deskflow::platform::isWindows());

  ui->sbPort->setEnabled(writable);
  ui->comboInterface->setEnabled(writable);
  ui->comboLogLevel->setEnabled(writable);
  ui->groupLogToFile->setEnabled(writable);
  ui->comboLanguage->setEnabled(writable);
  ui->cbShowVersion->setEnabled(writable);
  ui->cbGuiDebug->setEnabled(writable);
  ui->rbIconColorful->setEnabled(writable);
  ui->rbIconMono->setEnabled(writable);
  ui->rbAutoHide->setEnabled(writable);
  ui->rbShowOnStart->setEnabled(writable);
  ui->btnClearAllSettings->setEnabled(writable);
  ui->cbAutoUpdate->setEnabled(writable);
  ui->cbStartAtLogin->setEnabled(
      writable && m_loginStartupState != WindowsLoginStartup::State::Conflict &&
      m_loginStartupState != WindowsLoginStartup::State::Error
  );
  ui->cbPreventSleep->setEnabled(writable);
  ui->lineTlsCertPath->setEnabled(writable);
  ui->comboTlsKeyLength->setEnabled(writable);
  ui->rbCloseToTray->setEnabled(writable);
  ui->rbExitOnClose->setEnabled(writable);
  ui->cbRunEnterCommand->setEnabled(writable);
  ui->cbRunExitCommand->setEnabled(writable);
  ui->lineCommandEnter->setEnabled(writable && ui->cbRunEnterCommand->isChecked());
  ui->lineCommandExit->setEnabled(writable && ui->cbRunExitCommand->isChecked());

  // Portable mode only ever applies to Windows.
  // Daemon options should only be available on Windows when *not* in portable mode.
  if (!Settings::isPortableMode()) {
    ui->groupService->setEnabled(writable);
    ui->cbElevateDaemon->setEnabled(writable && serviceChecked);
  } else if (ui->groupService->isVisibleTo(ui->tabAdvanced)) {
    ui->groupService->setVisible(false);
  }

  ui->widgetLogFilename->setEnabled(writable && logToFile);

  updateTlsControlsEnabled();
  updateFullControl();
}

void SettingsDialog::logLevelChanged()
{
  ui->lblDebugWarning->setVisible(ui->comboLogLevel->currentIndex() > static_cast<int>(LogLevel::Level::Info));
}

bool SettingsDialog::coreSettingsModified() const
{
  const auto processMode = Settings::value(Settings::Core::ProcessMode).value<Settings::ProcessMode>();

  return (m_cachePath != Settings::value(Settings::Core::FileTransferCachePath).toString()) ||
         (m_cacheLimitGiB != Settings::value(Settings::Core::FileTransferCacheLimitGiB).toInt()) ||
         (ui->sbPort->value() != Settings::value(Settings::Core::Port).toInt()) ||
         (ui->comboInterface->currentData().toString() != Settings::value(Settings::Core::Interface).toString()) ||
         (LogLevel::fromOption(ui->comboLogLevel->currentData().toString()) !=
          LogLevel::fromOption(Settings::logLevelText())) ||
         (ui->groupLogToFile->isChecked() != Settings::value(Settings::Log::ToFile).toBool()) ||
         (ui->lineLogFilename->text() != Settings::value(Settings::Log::File).toString()) ||
         (ui->cbPreventSleep->isChecked() != Settings::value(Settings::Core::PreventSleep).toBool()) ||
         (ui->cbFileTransfer->isChecked() != Settings::value(Settings::Core::FileTransferEnabled).toBool()) ||
         (ui->cbElevateDaemon->isChecked() != Settings::value(Settings::Daemon::Elevate).toBool()) ||
         (ui->groupService->isChecked() != (processMode == Settings::ProcessMode::Service)) ||
         (ui->lineTlsCertPath->text() != Settings::value(Settings::Security::Certificate).toString()) ||
         (ui->comboTlsKeyLength->currentText() != Settings::value(Settings::Security::KeySize).toString()) ||
         (ui->groupSecurity->isChecked() != Settings::value(Settings::Security::TlsEnabled).toBool()) ||
         (ui->cbRequireClientCert->isChecked() != Settings::value(Settings::Security::CheckPeers).toBool()) ||
         (ui->cbRunEnterCommand->isChecked() != Settings::value(Settings::Core::EnableEnterCommand).toBool()) ||
         (ui->cbRunExitCommand->isChecked() != Settings::value(Settings::Core::EnableExitCommand).toBool()) ||
         (ui->lineCommandEnter->text() != Settings::value(Settings::Core::ScreenEnterCommand).toString()) ||
         (ui->lineCommandExit->text() != Settings::value(Settings::Core::ScreenExitCommand).toString());
}

bool SettingsDialog::isModified() const
{
  return coreSettingsModified() ||
         (ui->comboCacheCleanup->currentIndex() !=
          ui->comboCacheCleanup->findData(Settings::value(Settings::Core::FileTransferCacheCleanup))) ||
         (ui->rbAutoHide->isChecked() != Settings::value(Settings::Gui::Autohide).toBool()) ||
         (ui->rbCloseToTray->isChecked() != Settings::value(Settings::Gui::CloseToTray).toBool()) ||
         (ui->cbAutoUpdate->isChecked() != Settings::value(Settings::Gui::AutoUpdateCheck).toBool()) ||
         (deskflow::platform::isWindows() &&
          (ui->cbStartAtLogin->isChecked() != (m_loginStartupState == WindowsLoginStartup::State::Enabled ||
                                               m_loginStartupState == WindowsLoginStartup::State::OtherInstallation) ||
           m_loginStartupState == WindowsLoginStartup::State::OtherInstallation)) ||
         (ui->cbGuiDebug->isChecked() != Settings::value(Settings::Log::GuiDebug).toBool()) ||
         (ui->cbShowVersion->isChecked() != Settings::value(Settings::Gui::ShowVersionInTitle).toBool()) ||
         (ui->rbIconMono->isChecked() != Settings::value(Settings::Gui::SymbolicTrayIcon).toBool()) ||
         (I18N::nativeTo639Name(ui->comboLanguage->currentText()) !=
          Settings::value(Settings::Core::Language).toString());
}

bool SettingsDialog::isDefault() const
{
  const auto processMode = Settings::defaultValue(Settings::Core::ProcessMode).value<Settings::ProcessMode>();
  const auto logLevelIndex =
      static_cast<int>(LogLevel::fromOption(Settings::defaultValue(Settings::Log::Level).toString()));

  return (
      (m_cachePath == Settings::defaultValue(Settings::Core::FileTransferCachePath).toString()) &&
      (m_cacheLimitGiB == Settings::defaultValue(Settings::Core::FileTransferCacheLimitGiB).toInt()) &&
      (ui->comboCacheCleanup->currentData() == Settings::defaultValue(Settings::Core::FileTransferCacheCleanup)) &&
      (ui->sbPort->value() == Settings::defaultValue(Settings::Core::Port).toInt()) &&
      (ui->comboLogLevel->currentIndex() == logLevelIndex) &&
      (ui->groupLogToFile->isChecked() == Settings::defaultValue(Settings::Log::ToFile).toBool()) &&
      (ui->lineLogFilename->text() == Settings::defaultValue(Settings::Log::File).toString()) &&
      (ui->rbAutoHide->isChecked() == Settings::defaultValue(Settings::Gui::Autohide).toBool()) &&
      (ui->cbPreventSleep->isChecked() == Settings::defaultValue(Settings::Core::PreventSleep).toBool()) &&
      (ui->cbFileTransfer->isChecked() == Settings::defaultValue(Settings::Core::FileTransferEnabled).toBool()) &&
      (ui->rbCloseToTray->isChecked() == Settings::defaultValue(Settings::Gui::CloseToTray).toBool()) &&
      (ui->cbElevateDaemon->isChecked() == Settings::defaultValue(Settings::Daemon::Elevate).toBool()) &&
      (ui->cbAutoUpdate->isChecked() == Settings::defaultValue(Settings::Gui::AutoUpdateCheck).toBool()) &&
      (!deskflow::platform::isWindows() || !ui->cbStartAtLogin->isChecked()) &&
      (ui->cbGuiDebug->isChecked() == Settings::defaultValue(Settings::Log::GuiDebug).toBool()) &&
      (ui->cbShowVersion->isChecked() == Settings::defaultValue(Settings::Gui::ShowVersionInTitle).toBool()) &&
      (ui->rbIconMono->isChecked() == Settings::defaultValue(Settings::Gui::SymbolicTrayIcon).toBool()) &&
      (ui->groupService->isChecked() == (processMode == Settings::ProcessMode::Service)) &&
      (ui->comboInterface->currentIndex() == 0) &&
      (ui->lineTlsCertPath->text() == Settings::defaultValue(Settings::Security::Certificate).toString()) &&
      (ui->comboTlsKeyLength->currentText() == Settings::defaultValue(Settings::Security::KeySize).toString()) &&
      (ui->groupSecurity->isChecked() == Settings::defaultValue(Settings::Security::TlsEnabled).toBool()) &&
      (ui->cbRequireClientCert->isChecked() == Settings::defaultValue(Settings::Security::CheckPeers).toBool()) &&
      (ui->lineCommandEnter->text() == Settings::defaultValue(Settings::Core::ScreenEnterCommand).toString()) &&
      (ui->lineCommandExit->text() == Settings::defaultValue(Settings::Core::ScreenExitCommand).toString()) &&
      (ui->cbRunEnterCommand->isChecked() == Settings::defaultValue(Settings::Core::EnableEnterCommand).toBool()) &&
      (ui->cbRunExitCommand->isChecked() == Settings::defaultValue(Settings::Core::EnableExitCommand).toBool()) &&
      (ui->comboLanguage->currentText() == "English")
  );
}

void SettingsDialog::resetToDefault()
{
  m_cachePath = Settings::defaultValue(Settings::Core::FileTransferCachePath).toString();
  m_cacheLimitGiB = Settings::defaultValue(Settings::Core::FileTransferCacheLimitGiB).toInt();
  ui->comboCacheCleanup->setCurrentIndex(
      ui->comboCacheCleanup->findData(Settings::defaultValue(Settings::Core::FileTransferCacheCleanup))
  );
  ui->sbPort->setValue(Settings::defaultValue(Settings::Core::Port).toInt());
  ui->comboLogLevel->setCurrentIndex(
      static_cast<int>(LogLevel::fromOption(Settings::defaultValue(Settings::Log::Level).toString()))
  );
  ui->groupLogToFile->setChecked(Settings::defaultValue(Settings::Log::ToFile).toBool());
  ui->lineLogFilename->setText(Settings::defaultValue(Settings::Log::File).toString());
  ui->cbPreventSleep->setChecked(Settings::defaultValue(Settings::Core::PreventSleep).toBool());
  ui->cbFileTransfer->setChecked(Settings::defaultValue(Settings::Core::FileTransferEnabled).toBool());
  ui->cbElevateDaemon->setChecked(Settings::defaultValue(Settings::Daemon::Elevate).toBool());
  ui->cbAutoUpdate->setChecked(Settings::defaultValue(Settings::Gui::AutoUpdateCheck).toBool());
  ui->cbStartAtLogin->setChecked(false);
  ui->cbGuiDebug->setChecked(Settings::defaultValue(Settings::Log::GuiDebug).toBool());
  ui->cbShowVersion->setChecked(Settings::defaultValue(Settings::Gui::ShowVersionInTitle).toBool());
  ui->cbRunEnterCommand->setChecked(Settings::defaultValue(Settings::Core::EnableEnterCommand).toBool());
  ui->cbRunExitCommand->setChecked(Settings::defaultValue(Settings::Core::EnableExitCommand).toBool());
  ui->lineCommandEnter->setText(Settings::defaultValue(Settings::Core::ScreenEnterCommand).toString());
  ui->lineCommandExit->setText(Settings::defaultValue(Settings::Core::ScreenExitCommand).toString());

  const auto autoHide = Settings::defaultValue(Settings::Gui::Autohide).toBool();
  ui->rbAutoHide->setChecked(autoHide);
  ui->rbShowOnStart->setChecked(!autoHide);

  const auto closeToTray = Settings::defaultValue(Settings::Gui::CloseToTray).toBool();
  ui->rbCloseToTray->setChecked(closeToTray);
  ui->rbExitOnClose->setChecked(!closeToTray);

  const auto processMode = Settings::defaultValue(Settings::Core::ProcessMode).value<Settings::ProcessMode>();
  ui->groupService->setChecked(processMode == Settings::ProcessMode::Service);

  if (!deskflow::platform::isWindows())
    ui->groupService->setVisible(false);

  if (Settings::defaultValue(Settings::Gui::SymbolicTrayIcon).toBool())
    ui->rbIconMono->setChecked(true);
  else
    ui->rbIconColorful->setChecked(true);

  ui->lblDebugWarning->setVisible(false);

  ui->comboInterface->setCurrentIndex(0);
  ui->comboLanguage->setCurrentText(I18N::toNativeName(QStringLiteral("en")));
  ui->lineTlsCertPath->setText(Settings::defaultValue(Settings::Security::Certificate).toString());
  ui->comboTlsKeyLength->setCurrentText(Settings::defaultValue(Settings::Security::KeySize).toString());
  ui->cbRequireClientCert->setChecked(Settings::defaultValue(Settings::Security::CheckPeers).toBool());
  ui->groupSecurity->setChecked(Settings::defaultValue(Settings::Security::TlsEnabled).toBool());

  qDebug() << "reset to default values";
  updateControls();
  setButtonBoxEnabledButtons();
}

void SettingsDialog::setButtonBoxEnabledButtons() const
{
  const bool modified = isModified();
  m_buttonBox->enableSave(modified || m_activeCertificateRegenerated);
  m_buttonBox->enableReset(modified);
  m_buttonBox->enableRestoreDefaults(!isDefault());
}

void SettingsDialog::setFullControlManager(FullControlManager *manager)
{
  m_fullControl = manager;
  connect(manager, &FullControlManager::statusChanged, this, &SettingsDialog::updateFullControl);
  connect(manager, &FullControlManager::busyChanged, this, &SettingsDialog::updateFullControl);
  connect(
      manager, &FullControlManager::finished, this,
      [this](FullControlManager::Action, bool succeeded, const QString &) {
        if (succeeded) {
          ui->groupService->setChecked(
              Settings::value(Settings::Core::ProcessMode).value<Settings::ProcessMode>() ==
              Settings::ProcessMode::Service
          );
          updateFullControl();
        }
      }
  );
  updateFullControl();
  manager->refresh();
}

void SettingsDialog::requestFullControl(FullControlManager::Action action)
{
  if (!m_fullControl || m_fullControl->busy())
    return;
  if (isModified()) {
    QMessageBox::information(
        this, tr("Windows full control"), tr("Save or reset your pending settings before managing full control.")
    );
    return;
  }
  Q_EMIT requestFullControlAction(action);
}

void SettingsDialog::updateFullControl()
{
  ui->groupFullControl->setVisible(deskflow::platform::isWindows());
  const bool enabled = Settings::value(Settings::Gui::FullControlEnabled).toBool();
  const bool busy = m_fullControl && m_fullControl->busy();
  const bool installed = m_fullControl && m_fullControl->status().valid && m_fullControl->status().installed;
  ui->btnFullControlInstall->setEnabled(m_fullControl && !busy && Settings::isWritable());
  ui->btnFullControlApply->setEnabled(installed && !busy && Settings::isWritable());
  ui->btnFullControlUninstall->setEnabled(installed && !busy && Settings::isWritable());
  ui->groupService->setEnabled(!enabled && !busy && Settings::isWritable());
  ui->btnClearAllSettings->setEnabled(!enabled && !busy && Settings::isWritable());
  m_buttonBox->setEnabled(!busy);
  if (!m_fullControl)
    return;
  const auto &status = m_fullControl->status();
  if (busy)
    ui->lblFullControlStatus->setText(tr("Checking or updating the full control component…"));
  else if (!status.valid)
    ui->lblFullControlStatus->setText(tr("Status unavailable: %1").arg(status.error));
  else if (!status.installed)
    ui->lblFullControlStatus->setText(tr("Not installed. Desktop mode remains available."));
  else
    ui->lblFullControlStatus->setText(
        (status.running ? tr("Installed and running: %1") : tr("Installed and stopped: %1")).arg(status.directory)
    );
}

SettingsDialog::~SettingsDialog() = default;

void SettingsDialog::manageFileCache()
{
  FileTransferCacheDialog dialog(m_cachePath, m_cacheLimitGiB, this);
  if (dialog.exec() != QDialog::Accepted)
    return;
  m_cachePath = dialog.cachePath();
  m_cacheLimitGiB = dialog.limitGiB();
  setButtonBoxEnabledButtons();
}
