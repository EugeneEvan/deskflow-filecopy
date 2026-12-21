/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 Deskflow Developers
 * SPDX-FileCopyrightText: (C) 2024 - 2026 Chris Rizzitello <sithord48@gmail.com>
 * SPDX-FileCopyrightText: (C) 2012 - 2024 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2008 Volker Lanz <vl@fidra.de>
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "MainWindow.h"
#include "ui_MainWindow.h"

#include "Diagnostic.h"
#include "StyleUtils.h"

#include "dialogs/AboutDialog.h"
#include "dialogs/ClientConfigDialog.h"
#include "dialogs/FingerprintDialog.h"
#include "dialogs/HelpDialog.h"
#include "dialogs/ServerConfigDialog.h"
#include "dialogs/SettingsDialog.h"

#include "common/PlatformInfo.h"
#include "common/Settings.h"
#include "common/UrlConstants.h"
#include "common/VersionInfo.h"
#include "gui/FileTransferIndicator.h"
#include "gui/Messages.h"
#include "gui/TlsUtility.h"
#include "gui/TrayActivation.h"
#include "gui/core/CoreProcess.h"
#include "gui/ipc/DaemonIpcClient.h"
#include "gui/widgets/LogDock.h"
#include "net/FingerprintDatabase.h"
#include "widgets/CacheStatusWidget.h"
#include "widgets/DeviceOverviewWidget.h"
#include "widgets/FileTransferWidget.h"
#include "widgets/StatusBar.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QDateTime>
#include <QDesktopServices>
#include <QFileDialog>
#include <QLabel>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLocale>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkInterface>
#include <QPushButton>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QResizeEvent>
#include <QSaveFile>
#include <QScreen>
#include <QScrollBar>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <memory>
#include <utility>

#if defined(Q_OS_MACOS)
#include <ApplicationServices/ApplicationServices.h>
#endif

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

using namespace deskflow::gui;

MainWindow::MainWindow()
    : ui{std::make_unique<Ui::MainWindow>()},
      m_coreProcess(m_serverConfig),
      m_trayIcon{new QSystemTrayIcon(this)},
      m_guiDupeChecker{new QLocalServer(this)},
      m_daemonIpcClient{new ipc::DaemonIpcClient(this)},
      m_logDock{new LogDock(this)},
      m_statusBar{new StatusBar(this)},
      m_deviceOverview{new DeviceOverviewWidget(this)},
      m_fileTransferWidget{new FileTransferWidget(this)},
      m_transferIndicator{new FileTransferIndicator(this)},
      m_cacheStatusWidget{new CacheStatusWidget(this)},
      m_menuFile{new QMenu(this)},
      m_menuEdit{new QMenu(this)},
      m_menuView{new QMenu(this)},
      m_menuHelp{new QMenu(this)},
      m_actionAbout{new QAction(this)},
      m_actionMinimize{new QAction(this)},
      m_actionQuit{new QAction(this)},
      m_actionTrayQuit{new QAction(this)},
      m_actionRestore{new QAction(this)},
      m_actionSettings{new QAction(this)},
      m_actionStartCore{new QAction(this)},
      m_actionRestartCore{new QAction(this)},
      m_actionStopCore{new QAction(this)},
      m_actionShowHelp{new QAction(this)},
      m_networkMonitor{new NetworkMonitor(this)}
{
  ui->setupUi(this);

  setWindowIcon(
      deskflow::platform::isWindows() ? QIcon(QStringLiteral(":/deskflow.ico")) : QIcon::fromTheme(kRevFqdnName)
  );

  addDockWidget(Qt::BottomDockWidgetArea, m_logDock);

  // Setup Actions
  m_actionAbout->setMenuRole(QAction::AboutRole);
  m_actionAbout->setIcon(QIcon::fromTheme(QIcon::ThemeIcon::HelpAbout));

  m_actionMinimize->setIcon(QIcon::fromTheme(QStringLiteral("window-minimize-pip")));
  m_actionRestore->setIcon(QIcon::fromTheme(QStringLiteral("window-restore-pip")));

  if (!deskflow::platform::isWindows()) {
    m_actionQuit->setShortcut(QKeySequence::Quit);
    m_actionTrayQuit->setShortcut(QKeySequence::Quit);
  }

  m_actionQuit->setIcon(QIcon::fromTheme("application-exit"));
  m_actionQuit->setMenuRole(QAction::QuitRole);

  m_actionTrayQuit->setIcon(QIcon::fromTheme("application-exit"));
  m_actionTrayQuit->setMenuRole(QAction::NoRole);

  m_actionSettings->setIcon(QIcon::fromTheme(QStringLiteral("configure")));
  m_actionSettings->setMenuRole(QAction::PreferencesRole);
  m_actionSettings->setShortcut(QKeySequence::Preferences);

  m_actionStartCore->setIcon(QIcon::fromTheme(QStringLiteral("system-run")));
  m_actionStartCore->setMenuRole(QAction::NoRole);

  m_actionRestartCore->setVisible(false);
  m_actionRestartCore->setIcon(QIcon::fromTheme(QStringLiteral("view-refresh")));
  m_actionRestartCore->setMenuRole(QAction::NoRole);

  m_actionStopCore->setIcon(QIcon::fromTheme(QIcon::ThemeIcon::ProcessStop));
  m_actionStopCore->setMenuRole(QAction::NoRole);

  m_actionShowHelp->setIcon(QIcon::fromTheme(QStringLiteral("question")));
  m_actionShowHelp->setMenuRole(QAction::NoRole);
  m_actionShowHelp->setShortcut(QKeySequence::HelpContents);

  // Setup the Instance Checking
  // In case of a previous crash remove first
  QLocalServer::removeServer(m_guiSocketName);
  m_guiDupeChecker->listen(m_guiSocketName);

  createMenuBar();
  setupControls();
  updateText();
  connectSlots();
  setupTrayIcon();
  updateScreenName();
  setHelpFilePath();

  qDebug().noquote() << "active settings path:" << Settings::settingsPath();

  // Force generation of a certificate on the host
  if (TlsUtility::isEnabled()) {
    if (Settings::value(Settings::Security::KeySize).toInt() < 2048) {
      QMessageBox::information(
          this, kAppName,
          tr("Your current TLS key is smaller than the minimum allowed size, A new key 2048-bit key will be generated.")
      );
      Settings::setValue(Settings::Security::KeySize, 2048);
    }
    if (!TlsUtility::isCertValid()) {
      generateCertificate();
    } else {
      m_fingerprint = {QCryptographicHash::Sha256, TlsUtility::certFingerprint()};
    }
  }

  applyConfig();
  m_statusBar->setSecurityIcon(TlsUtility::isEnabled());
  restoreWindow();

#ifdef Q_OS_MACOS
  // Route native quits (Cmd+Q / Apple menu Quit / Dock "Quit") to the usual close-to-tray decision instead.
  installQuitHandler([this] { return !maybeHideToTray(); });
#endif
}
MainWindow::~MainWindow()
{
  // Stop network monitoring
  if (m_networkMonitor) {
    m_networkMonitor->stopMonitoring();
  }

  m_guiDupeChecker->close();
  m_coreProcess.cleanup();
}

void MainWindow::restoreWindow()
{
  auto windowGeometry = Settings::value(Settings::Gui::WindowGeometry).toRect();
  auto *targetScreen = windowGeometry.isValid() ? QGuiApplication::screenAt(windowGeometry.center()) : screen();
  if (!targetScreen)
    targetScreen = QGuiApplication::primaryScreen();
  if (!targetScreen)
    return;
  // Replace the previous oversized default, preserve custom sizes, and keep
  // the window inside the available screen area on scaled displays.
  const auto available = targetScreen->availableGeometry().adjusted(8, 8, -8, -8);
  QSize preferred = windowGeometry.isValid() ? windowGeometry.size() : QSize(560, 300);
  if (preferred.height() < minimumHeight() || preferred == QSize(860, 720) || preferred == QSize(700, 440))
    preferred = QSize(560, 300);
  preferred = preferred.expandedTo(minimumSize()).boundedTo(available.size());
  if (!windowGeometry.isValid())
    windowGeometry = QRect(available.center() - QPoint(preferred.width() / 2, preferred.height() / 2), preferred);
  else
    windowGeometry.setSize(preferred);
  windowGeometry.moveLeft(
      std::clamp(windowGeometry.left(), available.left(), available.right() - preferred.width() + 1)
  );
  windowGeometry.moveTop(
      std::clamp(windowGeometry.top(), available.top(), available.bottom() - preferred.height() + 1)
  );
  setGeometry(windowGeometry);
  scheduleContentFit();
}

void MainWindow::scheduleContentFit()
{
  if (m_contentFitQueued)
    return;
  m_contentFitQueued = true;
  QTimer::singleShot(0, this, [this] {
    const int previousWidth = ui->contentScroll->viewport()->width();
    fitToContent();
    m_contentFitQueued = false;
    if (ui->contentScroll->viewport()->width() != previousWidth)
      scheduleContentFit();
  });
}

void MainWindow::fitToContent()
{
  if (isMaximized() || isFullScreen() || isMinimized() || !screen())
    return;
  ui->contentLayout->activate();
  const int contentWidth = ui->contentScroll->viewport()->width();
  const int contentHeight = ui->contentLayout->hasHeightForWidth()
                                ? ui->contentLayout->totalHeightForWidth(contentWidth)
                                : ui->contentLayout->totalSizeHint().height();
  const auto available = screen()->availableGeometry().adjusted(8, 8, -8, -8);
  const int frameHeight = std::max(0, frameGeometry().height() - height());
  const int maximumHeight = std::max(minimumHeight(), available.height() - frameHeight);

  // Budget for the menu, header, footer and dock before changing the viewport;
  // applying an uncapped size first would repeatedly toggle the scrollbar.
  const auto *scrollItem = ui->mainLayout->itemAt(ui->mainLayout->indexOf(ui->contentScroll));
  const int chromeHeight = sizeHint().height() - scrollItem->sizeHint().height();
  const int viewportHeight = std::clamp(contentHeight, 0, std::max(0, maximumHeight - chromeHeight));
  if (ui->contentScroll->minimumHeight() != viewportHeight || ui->contentScroll->maximumHeight() != viewportHeight) {
    ui->contentScroll->setFixedHeight(viewportHeight);
    layout()->activate();
  }
  resize(width(), std::min(sizeHint().height(), maximumHeight));
  if (frameGeometry().bottom() > available.bottom())
    move(x(), std::max(available.top(), y() - (frameGeometry().bottom() - available.bottom())));
}

void MainWindow::setupControls()
{
  secureSocket(false);

  ui->btnConfigureServer->setIcon(QIcon::fromTheme(QStringLiteral("configure")));
  ui->btnConfigureClient->setIcon(QIcon::fromTheme(QStringLiteral("configure")));

  if (Settings::value(Settings::Core::LastVersion).toString() != kVersion) {
    Settings::setValue(Settings::Core::LastVersion, kVersion);
  }

  if (!Settings::value(Settings::Gui::LogExpanded).toBool()) {
    m_logDock->hide();
  }

  ui->serverOptions->setVisible(false);
  ui->clientOptions->setVisible(false);

  const auto coreMode = Settings::value(Settings::Core::CoreMode).value<Settings::CoreMode>();
  ui->rbModeClient->setChecked(coreMode == Settings::CoreMode::Client);
  ui->rbModeServer->setChecked(coreMode == Settings::CoreMode::Server);

  ui->lineEditName->setValidator(new QRegularExpressionValidator(m_nameRegEx, this));
  ui->lineEditName->setVisible(false);
  ui->lineEditName->installEventFilter(this);

  if (deskflow::platform::isMac()) {
    ui->rbModeServer->setAttribute(Qt::WA_MacShowFocusRect, false);
    ui->rbModeClient->setAttribute(Qt::WA_MacShowFocusRect, false);
  } else {
    ui->btnSaveServerConfig->setIconSize(QSize(22, 22));
  }
  m_statusBar->setCompact(true);
  ui->footerLayout->insertWidget(2, m_statusBar);
  ui->deviceLayout->addWidget(m_deviceOverview);
  ui->transferLayout->addWidget(m_fileTransferWidget);
  ui->cacheLayout->addWidget(m_cacheStatusWidget);
  ui->transferContainer->setVisible(deskflow::platform::isWindows());
  ui->cacheContainer->setVisible(deskflow::platform::isWindows());
  m_fileTransferWidget->setAvailable(Settings::value(Settings::Core::FileTransferEnabled).toBool());
  m_cacheStatusWidget->refresh();
  ui->btnSettings->setIcon(QIcon::fromTheme(QStringLiteral("configure")));
  const bool needsConfiguration =
      coreMode == CoreMode::None ||
      (coreMode == CoreMode::Client && Settings::value(Settings::Client::RemoteHost).toString().isEmpty());
  ui->btnConnectionOptions->setChecked(needsConfiguration);
  ui->btnConnectionOptions->setArrowType(needsConfiguration ? Qt::DownArrow : Qt::RightArrow);
  ui->groupBox->setVisible(needsConfiguration);
  ui->btnLogs->setChecked(Settings::value(Settings::Gui::LogExpanded).toBool());
  ui->btnLogs->setArrowType(ui->btnLogs->isChecked() ? Qt::DownArrow : Qt::RightArrow);
  ui->contentScroll->setMinimumSize(0, 0);
  ui->contentWidget->installEventFilter(this);
  ui->topLevelWidget->installEventFilter(this);
  m_deviceOverview->installEventFilter(this);
  m_fileTransferWidget->installEventFilter(this);
  m_cacheStatusWidget->installEventFilter(this);
  ui->contentScroll->viewport()->installEventFilter(this);
  setMinimumSize(420, 220);
}

//////////////////////////////////////////////////////////////////////////////
// Begin slots
//////////////////////////////////////////////////////////////////////////////

// remember: using queued connection allows the render loop to run before
// executing the slot. the default is to instantly call the slot when the
// signal is emitted from the thread that owns the receiver's object.
void MainWindow::connectSlots()
{
  connect(Settings::instance(), &Settings::serverSettingsChanged, this, &MainWindow::serverConfigSaving);
  connect(Settings::instance(), &Settings::settingsChanged, this, &MainWindow::settingsChanged);

  connect(&m_coreProcess, &CoreProcess::error, this, &MainWindow::coreProcessError);
  connect(&m_coreProcess, &CoreProcess::fullControlError, this, [this](const QString &message) {
    QMessageBox::warning(this, tr("Windows full control"), message);
  });
  connect(m_coreProcess.fullControlManager(), &FullControlManager::busyChanged, this, [this](bool busy) {
    ui->btnToggleCore->setEnabled(!busy);
    ui->btnRestartCore->setEnabled(!busy && m_coreProcess.isStarted());
    m_actionStartCore->setEnabled(!busy);
    m_actionStopCore->setEnabled(!busy && m_coreProcess.isStarted());
    m_actionRestartCore->setEnabled(!busy && m_coreProcess.isStarted());
    if (!busy)
      coreProcessStateChanged(m_coreProcess.processState());
  });
  connect(&m_coreProcess, &CoreProcess::logLine, this, &MainWindow::handleLogLine);
  connect(
      &m_coreProcess, &CoreProcess::processStateChanged, this, &MainWindow::coreProcessStateChanged,
      Qt::QueuedConnection
  );
  connect(&m_coreProcess, &CoreProcess::connectionStateChanged, this, &MainWindow::coreConnectionStateChanged);
  connect(&m_coreProcess, &CoreProcess::connectionEndpointsChanged, this, &MainWindow::updateDeviceOverview);
  connect(&m_coreProcess, &CoreProcess::secureSocket, this, &MainWindow::secureSocket);
  connect(
      &m_coreProcess, &CoreProcess::daemonIpcClientConnectionFailed, this, &MainWindow::daemonIpcClientConnectionFailed
  );
  connect(&m_coreProcess, &CoreProcess::securityLevelChanged, m_statusBar, &StatusBar::setSecurityLevel);

  connect(m_actionAbout, &QAction::triggered, this, &MainWindow::openAboutDialog);
  connect(m_actionMinimize, &QAction::triggered, this, &MainWindow::hide);

  connect(m_actionQuit, &QAction::triggered, this, &MainWindow::close);
  connect(m_actionTrayQuit, &QAction::triggered, this, &MainWindow::close);
  connect(m_actionRestore, &QAction::triggered, this, &MainWindow::showAndActivate);
  connect(m_actionSettings, &QAction::triggered, this, &MainWindow::openSettings);
  connect(m_actionStartCore, &QAction::triggered, this, &MainWindow::startCore);
  connect(m_actionRestartCore, &QAction::triggered, this, &MainWindow::resetCore);
  connect(m_actionStopCore, &QAction::triggered, this, &MainWindow::stopCore);
  connect(m_actionShowHelp, &QAction::triggered, this, &MainWindow::showHelpViewer);

  // Mac os tray will only show a menu
  if (!deskflow::platform::isMac())
    connect(m_trayIcon, &QSystemTrayIcon::activated, this, &MainWindow::trayIconActivated);

  connect(&m_coreProcess, &CoreProcess::connectedClientsChanged, this, &MainWindow::serverClientsChanged);
  connect(&m_coreProcess, &CoreProcess::unrecognisedClient, this, &MainWindow::handleUnrecognisedClient);
  connect(&m_coreProcess, &CoreProcess::connectionRefused, this, &MainWindow::handleConnectionRefused);
  connect(&m_coreProcess, &CoreProcess::retryIn, this, &MainWindow::updateTimeoutDelay);
  connect(&m_coreProcess, &CoreProcess::peerFingerprint, this, &MainWindow::handlePeerFingerprint);
  connect(&m_coreProcess, &CoreProcess::missingKeyboardLayouts, this, &MainWindow::handleMissingKeyboardLayouts);
  connect(
      &m_coreProcess, &CoreProcess::fileTransferStatusChanged, m_fileTransferWidget, &FileTransferWidget::setStatus
  );
  connect(m_fileTransferWidget, &FileTransferWidget::cancelRequested, &m_coreProcess, &CoreProcess::cancelFileTransfer);
  connect(m_transferIndicator, &FileTransferIndicator::iconChanged, m_trayIcon, &QSystemTrayIcon::setIcon);
  connect(m_transferIndicator, &FileTransferIndicator::toolTipChanged, m_trayIcon, &QSystemTrayIcon::setToolTip);
  connect(m_fileTransferWidget, &FileTransferWidget::presentationChanged, this, &MainWindow::updateTransferIndicator);
  connect(
      &m_coreProcess, &CoreProcess::fileTransferAvailabilityChanged, m_fileTransferWidget,
      &FileTransferWidget::setRuntimeAvailability
  );
  const auto clipboardChanged = [this] {
#ifdef Q_OS_WIN
    // Ready can arrive before Qt or core IPC dispatches our publication notification.
    if (GetClipboardSequenceNumber() == m_successClipboardSequence)
      return;
#endif
    m_transferIndicator->clipboardChanged();
    m_fileTransferWidget->clearClipboardResult();
  };
  connect(&m_coreProcess, &CoreProcess::fileTransferClipboardChanged, this, clipboardChanged);
  connect(QApplication::clipboard(), &QClipboard::changed, this, [clipboardChanged](QClipboard::Mode mode) {
    if (mode == QClipboard::Clipboard)
      clipboardChanged();
  });
  connect(m_fileTransferWidget, &FileTransferWidget::cacheChanged, m_cacheStatusWidget, &CacheStatusWidget::refresh);
  connect(m_cacheStatusWidget, &CacheStatusWidget::manageRequested, this, [this] { openSettingsPage(true); });
  connect(ui->btnSettings, &QPushButton::clicked, this, &MainWindow::openSettings);
  connect(ui->btnConnectionOptions, &QToolButton::toggled, this, [this](bool checked) {
    ui->groupBox->setVisible(checked);
    ui->btnConnectionOptions->setArrowType(checked ? Qt::DownArrow : Qt::RightArrow);
    if (checked)
      updateNetworkInfo();
  });
  connect(ui->btnLogs, &QToolButton::clicked, m_logDock->toggleViewAction(), &QAction::trigger);

  if (Settings::value(Settings::Gui::AutoStartCore).toBool()) {
    connect(ui->btnToggleCore, &QPushButton::clicked, m_actionStopCore, &QAction::trigger, Qt::UniqueConnection);
  } else {
    connect(ui->btnToggleCore, &QPushButton::clicked, m_actionStartCore, &QAction::trigger, Qt::UniqueConnection);
  }

  connect(ui->btnRestartCore, &QPushButton::clicked, this, &MainWindow::resetCore);

  connect(ui->lineHostname, &QLineEdit::returnPressed, ui->btnRestartCore, &QPushButton::click);
  connect(ui->lineHostname, &QLineEdit::textChanged, this, &MainWindow::remoteHostChanged);

  connect(ui->btnSaveServerConfig, &QPushButton::clicked, this, &MainWindow::saveServerConfig);
  connect(ui->btnConfigureServer, &QPushButton::clicked, this, [this] { showConfigureServer(""); });
  connect(ui->btnConfigureClient, &QPushButton::clicked, this, [this] { showConfigureClient(); });
  connect(ui->lblComputerName, &QLabel::linkActivated, this, &MainWindow::openSettings);

  connect(ui->rbModeServer, &QRadioButton::toggled, this, &MainWindow::coreModeToggled);
  connect(ui->rbModeClient, &QRadioButton::toggled, this, &MainWindow::coreModeToggled);

  connect(m_logDock->toggleViewAction(), &QAction::toggled, this, &MainWindow::toggleLogVisible);
  connect(m_logDock, &QDockWidget::topLevelChanged, this, &MainWindow::scheduleContentFit);

  connect(m_statusBar, &StatusBar::requestShowMyFingerprints, this, &MainWindow::showMyFingerprint);
  connect(m_statusBar, &StatusBar::requestUpdateVersion, this, &MainWindow::openGetNewVersionUrl);
  connect(&m_versionChecker, &VersionChecker::updateFound, m_statusBar, &StatusBar::updateFound);

  connect(m_guiDupeChecker, &QLocalServer::newConnection, this, &MainWindow::showAndActivate);

  connect(ui->btnEditName, &QPushButton::clicked, this, &MainWindow::showHostNameEditor);

  connect(ui->lineEditName, &QLineEdit::editingFinished, this, &MainWindow::setHostName);

  connect(m_networkMonitor, &NetworkMonitor::ipAddressesChanged, this, &MainWindow::updateIpLabel);
}

void MainWindow::toggleLogVisible(bool visible)
{
  // When the main window is hidden e.g. close to tray / minimized), this also triggers the log visibility toggle,
  // but we don't want to hide the log in this case since we would need to un-hide it when the window is shown again.
  if (!isVisible() || isMinimized()) {
    qDebug() << "not toggling log, window not visible";
    return;
  }

  const QSignalBlocker blocker(ui->btnLogs);
  ui->btnLogs->setChecked(visible);
  ui->btnLogs->setArrowType(visible ? Qt::DownArrow : Qt::RightArrow);
  Settings::setValue(Settings::Gui::LogExpanded, visible);
  if (visible && !m_logDock->isFloating())
    resizeDocks({m_logDock}, {std::max(130, height() / 3)}, Qt::Vertical);
  Settings::setValue(Settings::Gui::WindowGeometry, geometry());
  scheduleContentFit();
}

void MainWindow::settingsChanged(const QString &key)
{
  if (key.isEmpty() || key == Settings::Core::FileTransferEnabled)
    m_fileTransferWidget->setAvailable(Settings::value(Settings::Core::FileTransferEnabled).toBool());
  if (key.isEmpty() || key == Settings::Core::FileTransferCachePath || key == Settings::Core::FileTransferCacheLimitGiB)
    m_cacheStatusWidget->refresh();
  if (key == Settings::Log::Level) {
    m_coreProcess.applyLogLevel();
    return;
  }

  if (key == Settings::Core::ComputerName)
    updateScreenName();

  if ((key == Settings::Security::Certificate) || (key == Settings::Security::KeySize) ||
      (key == Settings::Security::TlsEnabled) || (key == Settings::Security::CheckPeers)) {
    if (TlsUtility::isEnabled()) {
      if (!TlsUtility::isCertValid()) {
        qWarning() << tr("invalid certificate, generating a new one");
        TlsUtility::generateCertificate();
      }
      m_fingerprint = {QCryptographicHash::Sha256, TlsUtility::certFingerprint()};
      updateFingerprintButton();
    }
    updateSecurityIcon(m_statusBar->securityIconVisible());
    return;
  }
}

void MainWindow::serverConfigSaving()
{
  m_serverConfig.commit();
  updateDeviceOverview();
}

void MainWindow::trayIconActivated(QSystemTrayIcon::ActivationReason reason)
{
  const bool failed = m_transferIndicator->visualState() == FileTransferIndicator::VisualState::Failed;
  switch (trayAction(reason, isVisible(), failed)) {
  case TrayAction::Ignore:
    return;
  case TrayAction::Hide:
    hide();
    return;
  case TrayAction::Show:
    showAndActivate();
    if (failed)
      m_transferIndicator->acknowledgeFailure();
    return;
  }
}

void MainWindow::coreProcessError(CoreProcess::Error error)
{
  if (error == CoreProcess::Error::AddressMissing) {
    QMessageBox::warning(
        this, tr("Address missing"), tr("Please enter the hostname or IP address of the other computer.")
    );
  } else if (error == CoreProcess::Error::StartFailed) {
    show();
    auto message = tr("The Core executable could not be started.\n"
                      "Please check if you have sufficient permissions to run %1.")
                       .arg(kCoreBinName);

    if (Settings::value(Settings::Core::CoreMode) == Settings::CoreMode::Server) {
      const auto mode =
          Settings::value(Settings::Server::ExternalConfigFile).toBool() ? tr("read") : tr("read and write");
      message.append(tr("\nAdditionally, check you are able to %1 the server config file: %2")
                         .arg(mode, Settings::serverConfigFile()));
    }
    QMessageBox::warning(this, kAppName, message);
  }
}

void MainWindow::startCore()
{
  if (Settings::value(Settings::Gui::FullControlEnabled).toBool()) {
    m_coreProcess.start();
    return;
  }
  // Save current IP state when server starts
  if (m_coreProcess.mode() == CoreMode::Server && Settings::value(Settings::Core::Interface).toString().isEmpty()) {
    m_serverStartIPs = NetworkMonitor::validAddresses();
    m_serverStartSuggestedIP = m_serverStartIPs.isEmpty() ? "" : m_serverStartIPs.first();
  }

  m_actionStartCore->setVisible(false);
  m_actionRestartCore->setVisible(true);
  m_coreProcess.start();
}

void MainWindow::stopCore()
{
  if (Settings::value(Settings::Gui::FullControlEnabled).toBool()) {
    m_coreProcess.stop();
    return;
  }
  qDebug() << "stopping core process";
  m_coreProcess.stop();
  m_actionStartCore->setVisible(true);
  m_actionRestartCore->setVisible(false);
}

void MainWindow::clearSettings()
{
  qDebug() << "clearing settings";

  m_networkMonitor->stopMonitoring();

  disconnect(&m_coreProcess, nullptr, this, nullptr);
  disconnect(&m_versionChecker, nullptr, this, nullptr);
  disconnect(m_guiDupeChecker, nullptr, this, nullptr);
  disconnect(m_trayIcon, nullptr, this, nullptr);
  disconnect(m_logDock->toggleViewAction(), nullptr, this, nullptr);

  m_coreProcess.stop();
  m_coreProcess.clearSettings();

  m_saveOnExit = false;
  diagnostic::clearSettings(true);
}

bool MainWindow::saveServerConfig()
{
  QString fileName = QFileDialog::getSaveFileName(this, tr("Save server configuration as..."));

  if (!fileName.isEmpty() && !m_serverConfig.save(fileName)) {
    QMessageBox::warning(this, tr("Save failed"), tr("Could not save server configuration to file."));
    return true;
  }

  return false;
}

void MainWindow::openAboutDialog()
{
  AboutDialog about(this);
  about.exec();
}

void MainWindow::openGetNewVersionUrl() const
{
  QDesktopServices::openUrl(QUrl(kUrlDownload));
}

void MainWindow::openSettings()
{
  openSettingsPage(false);
}

void MainWindow::openSettingsPage(bool fileTransfer)
{
  auto dialog = SettingsDialog(this, m_serverConfig);
  dialog.setFullControlManager(m_coreProcess.fullControlManager());
  connect(&dialog, &SettingsDialog::requestFullControlAction, &m_coreProcess, &CoreProcess::manageFullControl);
  if (fileTransfer)
    dialog.selectFileTransferTab();

  connect(&dialog, &SettingsDialog::requestRemoveAllSettings, this, &MainWindow::clearSettings, Qt::UniqueConnection);
  const auto result = dialog.exec();
  // Cache cleanup is immediate even if the user later cancels preferences.
  m_cacheStatusWidget->refresh();
  if (result == QDialog::Accepted) {
    Settings::save();
    disconnect(&dialog, &SettingsDialog::requestRemoveAllSettings, nullptr, nullptr);

    // Replacing the certificate at the same path does not emit settingsChanged.
    if (dialog.activeCertificateRegenerated())
      settingsChanged(Settings::Security::Certificate);
    applyConfig();

    if (dialog.requiresCoreRestart() && m_coreProcess.isStarted()) {
      m_coreProcess.restart();
    }
  }
}

void MainWindow::resetCore()
{
  m_coreProcess.restart();
}

void MainWindow::showMyFingerprint()
{
  FingerprintDialog fingerprintDialog(this, m_fingerprint);
  fingerprintDialog.exec();
}

void MainWindow::coreModeToggled(bool checked)
{
  // this method is called when rbClient or rbServer toggles
  // with both being in the same group one must be turned on if the other is turned off
  // only react to toggle on to avoid calling everything twice when the user switches modes
  if (!checked)
    return;

  Settings::CoreMode mode = Settings::CoreMode::None;

  if (ui->rbModeServer->isChecked())
    mode = Settings::CoreMode::Server;
  if (ui->rbModeClient->isChecked())
    mode = Settings::CoreMode::Client;

  qDebug() << QStringLiteral("change mode to: %1").arg(QVariant::fromValue(mode).toString());

  if (m_coreProcess.isStarted() && m_coreProcess.mode() != mode)
    m_coreProcess.stop();
  if (m_coreProcess.mode() != mode)
    m_connectedClients.clear();
  m_coreProcess.setMode(mode);

  Settings::setValue(Settings::Core::CoreMode, mode);
  Settings::save();

  updateModeControls();
}

void MainWindow::updateModeControls()
{
  const auto mode = m_coreProcess.mode();
  const bool isServer = mode == Settings::CoreMode::Server;
  const bool isClient = mode == Settings::CoreMode::Client;

  ui->serverOptions->setVisible(isServer);
  ui->clientOptions->setVisible(isClient);
  ui->lblNoMode->setVisible(!isServer && !isClient);
  toggleCanRunCore(canRunCore());

  ui->lblIpAddresses->setVisible(
      (isClient && !Settings::value(Settings::Core::Interface).toString().isEmpty()) || isServer
  );

  if (ui->lblIpAddresses->isVisible())
    updateNetworkInfo();

  if (isServer) {
    m_networkMonitor->startMonitoring();
  } else {
    m_networkMonitor->stopMonitoring();
  }

  if (isServer || isClient)
    updateModeControlLabels();
  updateDeviceOverview();
  updateConnectionSummary();
}

void MainWindow::updateModeControlLabels()
{
  const bool isServer = m_coreProcess.mode() == CoreMode::Server;
  const bool isStarted = m_coreProcess.isStarted();

  QString startText;
  QString stopText;
  QIcon startIcon;
  QIcon stopIcon;

  if (isServer) {
    startText = tr("Start");
    stopText = tr("Stop");
    startIcon = QIcon::fromTheme(QStringLiteral("system-run"));
    stopIcon = QIcon::fromTheme(QIcon::ThemeIcon::ProcessStop);
  } else {
    startText = tr("Connect");
    stopText = tr("Disconnect");
    startIcon = QIcon::fromTheme(QStringLiteral("network-connect"));
    stopIcon = QIcon::fromTheme(QStringLiteral("network-disconnect"));
  }

  m_actionStartCore->setText(startText);
  m_actionStartCore->setIcon(startIcon);
  m_actionStopCore->setText(stopText);
  m_actionStopCore->setIcon(stopIcon);

  if (isStarted) {
    ui->btnToggleCore->setText(stopText);
    ui->btnToggleCore->setIcon(stopIcon);
  } else {
    ui->btnToggleCore->setText(startText);
    ui->btnToggleCore->setIcon(startIcon);
  }
}

void MainWindow::updateSecurityIcon(bool visible)
{
  m_statusBar->setSecurityIconVisible(visible);
  if (!visible)
    return;
  m_statusBar->setSecurityIcon(TlsUtility::isEnabled());
}

void MainWindow::updateNetworkInfo()
{
  const auto mode = m_coreProcess.mode();
  if (mode == CoreMode::None) {
    return;
  }

  if (mode == CoreMode::Server)
    updateIpLabel(NetworkMonitor::validAddresses());
  else
    updateIpLabel({Settings::value(Settings::Core::Interface).toString()});
}

void MainWindow::serverConnectionConfigureClient(const QString &clientName)
{
  m_serverConfigDialogVisible = true;
  ServerConfigDialog dialog(this, m_serverConfig);
  if (dialog.addClient(clientName) && dialog.exec() == QDialog::Accepted) {
    m_coreProcess.restart();
  }
  m_serverConfigDialogVisible = false;
}

//////////////////////////////////////////////////////////////////////////////
// End slots
//////////////////////////////////////////////////////////////////////////////

void MainWindow::open()
{
  if (!Settings::value(Settings::Gui::Autohide).toBool())
    showAndActivate();
  else if (deskflow::platform::isMac())
    // macOS to call hide after this function ends
    QTimer::singleShot(1, this, &MainWindow::hide);
  else
    hide();

  // if a critical error was shown just before the main window (i.e. on app
  // load), it will be hidden behind the main window. therefore we need to raise
  // it up in front of the main window.
  // HACK: because the `onShown` event happens just as the window is shown, the
  // message box has a chance of being raised under the main window. to solve
  // this we delay the error dialog raise by a split second. this seems a bit
  // hacky and fragile, so maybe there's a better approach.
  const auto kCriticalDialogDelay = 100;
  QTimer::singleShot(kCriticalDialogDelay, this, &messages::raiseCriticalDialog);

  if (!Settings::value(Settings::Gui::AutoUpdateCheck).isValid()) {
    Settings::setValue(Settings::Gui::AutoUpdateCheck, messages::showUpdateCheckOption(this));
  }

  if (Settings::value(Settings::Gui::AutoUpdateCheck).toBool()) {
    m_versionChecker.checkLatest();
  } else {
    qDebug() << "skipping check for new version, disabled";
  }

  if (Settings::value(Settings::Gui::AutoStartCore).toBool()) {
    if (ui->rbModeClient->isChecked() && ui->lineHostname->text().isEmpty())
      return;
    startCore();
  } else if (Settings::value(Settings::Gui::FullControlEnabled).toBool()) {
    m_coreProcess.fullControlManager()->refresh();
  }
}

void MainWindow::createMenuBar()
{
  m_menuFile->addAction(m_actionStartCore);
  m_menuFile->addAction(m_actionRestartCore);
  m_menuFile->addAction(m_actionStopCore);
  m_menuFile->addSeparator();
  m_menuFile->addAction(m_actionQuit);

  m_menuEdit->addAction(m_actionSettings);

  m_menuView->addAction(m_logDock->toggleViewAction());

  m_menuHelp->addAction(m_actionAbout);
  m_menuHelp->addAction(m_actionShowHelp);

  auto menuBar = new QMenuBar(this);
  menuBar->addMenu(m_menuFile);
  menuBar->addMenu(m_menuEdit);
  menuBar->addMenu(m_menuView);
  menuBar->addMenu(m_menuHelp);

  setMenuBar(menuBar);
}

#ifdef Q_OS_WIN
void MainWindow::saveClipboardImage()
{
  const auto image = QApplication::clipboard()->image();
  if (image.isNull()) {
    QMessageBox::information(this, tr("Save clipboard image as PNG..."), tr("The clipboard does not contain an image."));
    return;
  }

  QFileDialog dialog(
      this, tr("Save clipboard image as PNG..."), QStandardPaths::writableLocation(QStandardPaths::PicturesLocation),
      tr("PNG images (*.png)")
  );
  dialog.setAcceptMode(QFileDialog::AcceptSave);
  dialog.setDefaultSuffix(QStringLiteral("png"));
  dialog.selectFile(QStringLiteral("Screenshot-%1.png").arg(QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss")));
  if (dialog.exec() != QDialog::Accepted)
    return;

  QSaveFile file(dialog.selectedFiles().constFirst());
  if (file.open(QIODevice::WriteOnly) && image.save(&file, "PNG") && file.commit())
    return;

  QMessageBox::warning(this, tr("Save clipboard image as PNG..."), tr("Could not save the clipboard image as PNG."));
}
#endif

void MainWindow::setupTrayIcon()
{
  auto trayMenu = new QMenu(this);
  trayMenu->addActions(
      {m_actionStartCore, m_actionRestartCore, m_actionStopCore, m_actionMinimize, m_actionRestore, m_actionTrayQuit}
  );
  trayMenu->insertSeparator(m_actionMinimize);
#ifdef Q_OS_WIN
  auto *saveImage = new QAction(tr("Save clipboard image as PNG..."), this);
  connect(saveImage, &QAction::triggered, this, &MainWindow::saveClipboardImage);
  trayMenu->insertAction(m_actionTrayQuit, saveImage);
  m_menuEdit->addAction(saveImage);
#endif
  trayMenu->insertSeparator(m_actionTrayQuit);
  m_trayIcon->setContextMenu(trayMenu);

  setTrayIcon();
  m_trayIcon->show();
}

void MainWindow::applyConfig()
{
  if (Settings::value(Settings::Gui::ShowVersionInTitle).toBool()) {
    setWindowTitle(QStringLiteral("%1 - %2").arg(kAppName, kDisplayVersion));
  } else {
    setWindowTitle(kAppName);
  }

  if (const auto host = Settings::value(Settings::Client::RemoteHost).toString(); !host.isEmpty())
    ui->lineHostname->setText(host);

  updateFingerprintButton();
  setTrayIcon();

  if (const auto ip = Settings::value(Settings::Core::Interface).toString(); !ip.isEmpty()) {
    m_serverStartIPs = {ip};
    m_serverStartSuggestedIP = ip;
  }

  coreModeToggled(true);
}

void MainWindow::saveSettings() const
{
  if (ui->rbModeClient->isChecked()) {
    Settings::setValue(Settings::Core::CoreMode, Settings::CoreMode::Client);
  } else if (ui->rbModeServer->isChecked()) {
    Settings::setValue(Settings::Core::CoreMode, Settings::CoreMode::Server);
  }
  if (!ui->lineHostname->text().isEmpty())
    Settings::setValue(Settings::Client::RemoteHost, ui->lineHostname->text());
  Settings::save();
}

void MainWindow::setTrayIcon()
{
  if (deskflow::platform::isWindows()) {
    m_transferIndicator->setBaseIcon(QIcon(QStringLiteral(":/deskflow.ico")));
    return;
  }

  static const auto fallbackPath = QStringLiteral(":/icons/%1-%2/apps/64/%3");

  QString themeIcon = kRevFqdnName;
  if (!Settings::value(Settings::Gui::SymbolicTrayIcon).toBool()) {
    if (deskflow::platform::isMac())
      m_transferIndicator->setBaseIcon(QIcon::fromTheme(themeIcon));
    else
      m_transferIndicator->setBaseIcon(QIcon(fallbackPath.arg(kAppId, QStringLiteral("dark"), themeIcon)));
    return;
  }

  themeIcon.append(QStringLiteral("-symbolic"));

  auto icon = QIcon::fromTheme(themeIcon, QIcon(fallbackPath.arg(kAppId, iconMode(), themeIcon)));
  icon.setIsMask(true);
  m_transferIndicator->setBaseIcon(icon);
}

void MainWindow::handleLogLine(const QString &line)
{
  m_logDock->appendLine(line);
}

void MainWindow::handleUnrecognisedClient(const QString &clientName)
{
  if (m_ignoredClients.contains(clientName)) {
    qDebug("ignoring %s:", qPrintable(clientName));
    return;
  }

  if (m_newClientPromptShowing || m_serverConfigDialogVisible)
    return;

  if (Settings::value(Settings::Server::ExternalConfig).toBool())
    return;

  if (m_serverConfig.isFull() || m_serverConfig.screenExists(clientName))
    return;

  m_newClientPromptShowing = true;

  showAndActivate();

  if (deskflow::gui::messages::showNewClientPrompt(this, clientName)) {
    serverConnectionConfigureClient(clientName);
  } else {
    m_ignoredClients.insert(clientName);
  }

  m_newClientPromptShowing = false;
}

void MainWindow::handleConnectionRefused(deskflow::core::ConnectionRefusal reason)
{
  if (reason != deskflow::core::ConnectionRefusal::AlreadyConnected)
    return;

  if (!isVisible() || m_clientErrorVisible)
    return;

  m_clientErrorVisible = true;
  showAndActivate();

  const auto address = Settings::value(Settings::Client::RemoteHost).toString();
  QMessageBox::warning(
      this, tr("%1 Connection Error").arg(kAppName),
      tr("<p>Failed to connect to the server '%1'.</p>"
         "<p>A Client with your name is already connected to the server.</p>"
         "Please ensure that you're using a unique name and that only a "
         "single instance of the client process is running.</p>")
          .arg(address)
  );

  m_clientErrorVisible = false;
}

void MainWindow::handleMissingKeyboardLayouts(const QString &layouts)
{
  if (Settings::value(Settings::Gui::IgnoreMissingKeyboardLayouts).toBool())
    return;

  QMessageBox msgBox(this);
  msgBox.setIcon(QMessageBox::Warning);
  msgBox.setWindowTitle(tr("Missing Keyboard Layouts"));
  msgBox.setText(tr("<p>Keyboard layout support requires matching layouts on all computers. "
                    "The following layouts from the other computer are not installed on this computer:</p>"
                    "<p><b>%1</b></p>"
                    "<p>Please install them to enable support for these layouts.</p>")
                     .arg(layouts));

  auto *checkBox = new QCheckBox(tr("Don't show this again"), &msgBox);
  msgBox.setCheckBox(checkBox);
  msgBox.exec();

  if (checkBox->isChecked()) {
    Settings::setValue(Settings::Gui::IgnoreMissingKeyboardLayouts, true);
  }
}

void MainWindow::handlePeerFingerprint(const QString &fingerprint)
{
  const auto sha256Text = QString(fingerprint).remove(':');
  const Fingerprint sha256 = {QCryptographicHash::Sha256, QByteArray::fromHex(sha256Text.toLatin1())};

  const bool isClient = m_coreProcess.mode() == CoreMode::Client;
  if ((isClient && m_checkedServers.contains(sha256Text)) || (!isClient && m_checkedClients.contains(sha256Text))) {
    qDebug("ignoring fingerprint, already handled");
    return;
  }

  FingerprintDatabase db;
  db.read(trustedFingerprintDatabase());

  if (db.isTrusted(sha256)) {
    qDebug("fingerprint is trusted");
    return;
  }

  if (isClient) {
    m_checkedServers.append(sha256Text);
    m_coreProcess.stop();
  } else {
    m_checkedClients.append(sha256Text);
  }

  auto mode = isClient ? FingerprintDialogMode::Client : FingerprintDialogMode::Server;
  FingerprintDialog fingerprintDialog(this, m_fingerprint, mode, sha256);

  if (fingerprintDialog.exec() == QDialog::Accepted) {
    db.addTrusted(sha256);
    if (!db.write(trustedFingerprintDatabase())) {
      qCritical().noquote() << "unable to write fingerprint to db:" << trustedFingerprintDatabase();
      m_coreProcess.stop();
      return;
    }
    if (isClient) {
      m_checkedServers.removeAll(sha256Text);
      m_coreProcess.start();
    } else {
      m_checkedClients.removeAll(sha256Text);
    }
  }
}

bool MainWindow::maybeHideToTray()
{
  if (!Settings::value(Settings::Gui::CloseToTray).toBool()) {
    return false;
  }

  if (Settings::value(Settings::Gui::CloseReminder).toBool()) {
    messages::showCloseReminder(this);
    Settings::setValue(Settings::Gui::CloseReminder, false);
  }
  Settings::setValue(Settings::Gui::WindowGeometry, geometry());
  qDebug() << "hiding to tray";
  hide();
  return true;
}

void MainWindow::closeEvent(QCloseEvent *event)
{
  if (m_coreProcess.fullControlManager()->actionRunning()) {
    event->ignore();
    QMessageBox::information(
        this, tr("Windows full control"), tr("Wait for the full control operation to finish before exiting.")
    );
    return;
  }
  if (event->spontaneous() && maybeHideToTray()) {
    event->ignore();
    return;
  }

  if (m_saveOnExit) {
    Settings::setValue(Settings::Gui::WindowGeometry, geometry());
    Settings::setValue(Settings::Gui::AutoStartCore, m_coreProcess.isStarted());
  }
  qDebug() << "quitting application";

  // any connected dock view acitons will be triggered
  // disconnect them before accepting the event
  disconnect(m_logDock->toggleViewAction(), &QAction::toggled, nullptr, nullptr);

  event->accept();
  QApplication::quit();
}

void MainWindow::showFirstConnectedMessage()
{
  if (Settings::value(Settings::Gui::ShownFirstConnectedMessage).toBool())
    return;
  Settings::setValue(Settings::Gui::ShownFirstConnectedMessage, true);
  messages::showFirstConnectedMessage(this);
}

void MainWindow::updateStatus()
{
  using enum ProcessState;
  const auto connection = m_coreProcess.connectionState();
  const auto process = m_coreProcess.processState();
  const bool isServer = (m_coreProcess.mode() == CoreMode::Server);
  if (process == Stopped || process == Started) {
    updateNetworkInfo();
    ui->btnEditName->setVisible(process == Stopped);
  }
  m_statusBar->setStatus(connection, process, isServer);
  if (isServer && process == ProcessState::Started && connection == ConnectionState::Connected)
    m_statusBar->setServerClients(m_connectedClients);
  updateConnectionSummary();
  updateDeviceOverview();
}

void MainWindow::updateConnectionSummary()
{
  QString summary;
  switch (m_coreProcess.processState()) {
    using enum ProcessState;
  case Stopped:
    summary = tr("Not running");
    break;
  case Starting:
    summary = tr("Starting…");
    break;
  case Stopping:
    summary = tr("Stopping…");
    break;
  case RetryPending:
    summary = tr("Waiting to reconnect…");
    break;
  case Started:
    switch (m_coreProcess.connectionState()) {
      using enum ConnectionState;
    case Connected:
      summary = m_coreProcess.mode() == CoreMode::Server
                    ? (m_connectedClients.isEmpty() ? tr("Waiting for another computer")
                                                    : tr("Connected · %n computer(s)", "", m_connectedClients.size()))
                    : tr("Connected to server");
      break;
    case Listening:
      summary = tr("Waiting for another computer");
      break;
    case Connecting:
      summary = tr("Connecting…");
      break;
    case Disconnected:
      summary = tr("Disconnected");
      break;
    }
    break;
  }
  const bool connected = m_coreProcess.isStarted() && m_coreProcess.connectionState() == ConnectionState::Connected;
  const auto count = connected ? (m_coreProcess.mode() == CoreMode::Server ? m_connectedClients.size() : 1) : 0;
  const auto title = tr("Device connection (%1)").arg(count);
  ui->connectionStatus->setText(title);
  ui->connectionStatus->setAccessibleName(title);
  ui->connectionStatus->setToolTip(summary);

  const auto mode = m_coreProcess.mode();
  const auto role = mode == CoreMode::Server   ? tr("This computer · Server")
                    : mode == CoreMode::Client ? tr("This computer · Client")
                                               : tr("This computer");
  const bool becameConnected = connected && !m_transferConnected;
  m_transferConnected = connected;
  m_transferIndicator->setConnected(connected);
  m_transferIndicator->setConnectionToolTip(QStringLiteral("Deskflow FileCopy\n%1\n%2").arg(role, summary));
  if (connected && (becameConnected || m_fileTransferWidget->runtimeUnavailable()))
    updateTransferIndicator();
}

void MainWindow::updateTransferIndicator()
{
  auto status = m_fileTransferWidget->transferStatus();
  auto metrics = m_fileTransferWidget->transferMetrics();
  if (m_fileTransferWidget->runtimeUnavailable()) {
    // Keep the task identity so acknowledging its failure while the agent is
    // unavailable also suppresses the same failure after recovery.
    if (status.state != "failed") {
      status = {};
      status.id = QStringLiteral("file-agent-availability");
      status.state = QStringLiteral("failed");
    }
    metrics = {};
  } else if (m_fileTransferWidget->interrupted()) {
    status = {};
    status.id = QStringLiteral("connection-interrupted");
    status.state = QStringLiteral("failed");
    metrics = {};
  }
  if (status.state == "ready" || status.state == "completed") {
    if (m_successTransferId != status.id || m_successTransferState != status.state) {
      m_successTransferId = status.id;
      m_successTransferState = status.state;
#ifdef Q_OS_WIN
      m_successClipboardSequence = GetClipboardSequenceNumber();
#endif
    }
  } else {
    m_successTransferId.clear();
    m_successTransferState.clear();
  }
  auto detail = m_fileTransferWidget->detailText();
  if (status.transferring() && !status.awaitingCompletion() && status.bytesTotal > 0) {
    detail = tr("%1% transferred").arg(metrics.progress / 10);
    if (metrics.bytesPerSecond)
      detail +=
          QStringLiteral(" · %1/s").arg(QLocale().formattedDataSize(static_cast<qint64>(*metrics.bytesPerSecond)));
  }
  m_transferIndicator->apply(status, metrics, m_fileTransferWidget->statusText(), detail);
}

bool MainWindow::nativeEvent(const QByteArray &eventType, void *message, qintptr *result)
{
#ifdef Q_OS_WIN
  static const auto taskbarCreated = RegisterWindowMessageW(L"TaskbarButtonCreated");
  const auto *native = static_cast<MSG *>(message);
  if (native && taskbarCreated && native->message == taskbarCreated && m_transferIndicator) {
    m_transferIndicator->setWindowId(winId());
    m_transferIndicator->refreshTaskbar();
  }
#endif
  return QMainWindow::nativeEvent(eventType, message, result);
}

void MainWindow::showEvent(QShowEvent *event)
{
  QMainWindow::showEvent(event);
  if (m_transferIndicator) {
    m_transferIndicator->setWindowId(winId());
    m_transferIndicator->refreshTaskbar();
  }
}

void MainWindow::updateDeviceOverview()
{
  const auto mode = m_coreProcess.mode();
  const bool isServer = mode == CoreMode::Server;
  const bool isClient = mode == CoreMode::Client;
  const bool running = m_coreProcess.processState() == ProcessState::Started;
  const bool connected = running && m_coreProcess.connectionState() == ConnectionState::Connected;
  const auto localName = Settings::value(Settings::Core::ComputerName).toString();
  const auto &endpoints = m_coreProcess.connectionEndpoints();
  QStringList localAddresses;
  if (connected) {
    for (const auto &endpoint : endpoints) {
      if (!endpoint.localAddress.isEmpty() && !localAddresses.contains(endpoint.localAddress))
        localAddresses.append(endpoint.localAddress);
    }
  }
  DeviceOverviewWidget::Device local;
  local.name = localName;
  local.address = localAddresses.join(QStringLiteral(", "));
  local.role =
      isServer ? tr("This computer · Server") : (isClient ? tr("This computer · Client") : tr("This computer"));
  local.status = running ? tr("Running") : tr("Not running");
  local.local = true;
  local.connected = connected;
  QList<DeviceOverviewWidget::Device> devices;
  bool layoutKnown = isServer && !m_serverConfig.useExternalConfig();

  if (layoutKnown) {
    const int columns = std::max(1, Settings::value(Settings::Server::GridWidth).toInt());
    QStringList matchedClients;
    bool localAdded = false;
    int index = 0;
    for (const auto &screenConfig : std::as_const(m_serverConfig).screens()) {
      const int row = index / columns;
      const int column = index++ % columns;
      if (screenConfig.isNull())
        continue;
      if (screenConfig.isServer() || screenConfig.name() == localName) {
        local.row = row;
        local.column = column;
        devices.append(local);
        localAdded = true;
        continue;
      }
      DeviceOverviewWidget::Device peer;
      peer.name = screenConfig.name();
      peer.role = tr("Other computer · Client");
      peer.row = row;
      peer.column = column;
      for (const auto &client : m_connectedClients) {
        if (screenConfig.name() == client || screenConfig.aliases().contains(client)) {
          peer.connected = connected;
          matchedClients.append(client);
        }
      }
      peer.status = peer.connected ? tr("Connected") : tr("Offline");
      if (peer.connected) {
        for (const auto &endpoint : endpoints) {
          if (endpoint.name == screenConfig.name() || screenConfig.aliases().contains(endpoint.name)) {
            peer.address = endpoint.peerAddress;
            break;
          }
        }
      }
      devices.append(peer);
    }
    // A configuration file or a just-connected unknown client can lack a
    // reliable grid position. Never display an invented physical position.
    if (!localAdded ||
        std::any_of(m_connectedClients.cbegin(), m_connectedClients.cend(), [&matchedClients](const QString &client) {
          return !matchedClients.contains(client);
        }))
      layoutKnown = false;
  }

  if (!layoutKnown) {
    devices.clear();
    local.row = 0;
    local.column = 0;
    devices.append(local);
    if (isClient) {
      DeviceOverviewWidget::Device peer;
      peer.name = tr("Server computer");
      if (connected && !endpoints.isEmpty())
        peer.address = endpoints.front().peerAddress;
      peer.role = tr("Other computer · Server");
      peer.status = connected ? tr("Connected") : tr("Not connected");
      peer.connected = connected;
      peer.column = 1;
      devices.append(peer);
    } else if (isServer) {
      for (const auto &client : m_connectedClients) {
        DeviceOverviewWidget::Device peer;
        peer.name = client;
        if (connected) {
          for (const auto &endpoint : endpoints) {
            if (endpoint.name == client) {
              peer.address = endpoint.peerAddress;
              break;
            }
          }
        }
        peer.role = tr("Other computer · Client");
        peer.status = connected ? tr("Connected") : tr("Offline");
        peer.connected = connected;
        peer.column = devices.size();
        devices.append(peer);
      }
    }
  }
  m_deviceOverview->setDevices(devices, layoutKnown);
}

void MainWindow::coreProcessStateChanged(ProcessState state)
{
  using enum ProcessState;
  if (state == Stopped || state == RetryPending) {
    m_fileTransferWidget->setCoreStopped();
    m_connectedClients.clear();
  }
  updateStatus();
  if (state == Started) {
    qDebug() << "recording that core has started";
    Settings::setValue(Settings::Gui::AutoStartCore, true);
    if (m_coreProcess.mode() == CoreMode::Server &&
        !Settings::value(Settings::Gui::ShownServerFirstStartMessage).toBool()) {
      qDebug() << "starting core server for first time";
      messages::showFirstServerStartMessage(this);
      Settings::setValue(Settings::Gui::ShownServerFirstStartMessage, true);
    }
  }

  if (state == Started || state == Starting || state == RetryPending) {
    disconnect(ui->btnToggleCore, &QPushButton::clicked, m_actionStartCore, &QAction::trigger);
    connect(ui->btnToggleCore, &QPushButton::clicked, m_actionStopCore, &QAction::trigger, Qt::UniqueConnection);

    ui->btnRestartCore->setEnabled(true);
    m_actionStartCore->setVisible(false);
    m_actionRestartCore->setVisible(true);
    m_actionStopCore->setEnabled(true);

    if (state == Starting) {
      saveSettings();
    }

  } else {
    disconnect(ui->btnToggleCore, &QPushButton::clicked, m_actionStopCore, &QAction::trigger);
    connect(ui->btnToggleCore, &QPushButton::clicked, m_actionStartCore, &QAction::trigger, Qt::UniqueConnection);

    ui->btnRestartCore->setEnabled(false);
    m_actionStartCore->setVisible(true);
    m_actionRestartCore->setVisible(false);
    m_actionStopCore->setEnabled(false);
  }
  updateModeControlLabels();
}

void MainWindow::coreConnectionStateChanged(ConnectionState state)
{
  qDebug() << "core connection state changed:" << static_cast<int>(state);

  if (state != ConnectionState::Connected) {
    m_fileTransferWidget->setCoreStopped();
    m_fileTransferWidget->clearClipboardResult();
  }
  updateStatus();

  // always assume connection is not secure when connection changes
  // to anything except connected. the only way the padlock shows is
  // when the correct TLS version string is detected.
  if (state != ConnectionState::Connected) {
    m_connectedClients.clear();
    secureSocket(false);
    updateDeviceOverview();
    updateConnectionSummary();
  } else if (isVisible()) {
    showFirstConnectedMessage();
  }
}

void MainWindow::updateFingerprintButton()
{
  m_statusBar->setBtnFingerprintVisible(TlsUtility::isEnabled() && !m_fingerprint.data.isEmpty());
}

void MainWindow::hide()
{
  if (isVisible() && !isMinimized())
    Settings::setValue(Settings::Gui::WindowGeometry, normalGeometry());
#ifdef Q_OS_MACOS
  macOSNativeHide();
#else
  QMainWindow::hide();
#endif
  m_actionRestore->setVisible(true);
  m_actionMinimize->setVisible(false);
}

void MainWindow::changeEvent(QEvent *e)
{
  QMainWindow::changeEvent(e);
  if (e->type() == QEvent::PaletteChange) {
    updateIconTheme();
    setWindowIcon(
        deskflow::platform::isWindows() ? QIcon(QStringLiteral(":/deskflow.ico")) : QIcon::fromTheme(kRevFqdnName)
    );
    setTrayIcon();
  } else if (e->type() == QEvent::LanguageChange) {
    ui->retranslateUi(this);
    updateModeControlLabels();
    updateNetworkInfo();
    updateStatus();
    serverClientsChanged(m_connectedClients);
    updateText();
  }
}

bool MainWindow::eventFilter(QObject *obj, QEvent *event)
{
  if (event->type() == QEvent::LayoutRequest ||
      (obj == ui->contentScroll->viewport() && event->type() == QEvent::Resize &&
       static_cast<QResizeEvent *>(event)->size().width() != static_cast<QResizeEvent *>(event)->oldSize().width()))
    scheduleContentFit();
  if (obj != ui->lineEditName || event->type() != QEvent::KeyPress)
    return false;
  if (const auto keyEvent = static_cast<QKeyEvent *>(event); keyEvent->key() != Qt::Key_Escape)
    return false;
  ui->lineEditName->hide();
  ui->lblComputerName->show();
  ui->btnEditName->show();
  ui->lineEditName->setText(Settings::value(Settings::Core::ComputerName).toString());
  toggleCanRunCore(canRunCore());
  return true;
}

void MainWindow::updateText()
{
  m_menuFile->setTitle(tr("&File"));
  m_menuEdit->setTitle(tr("&Edit"));
  m_menuView->setTitle(tr("&View"));
  m_menuHelp->setTitle(tr("&Help"));

  m_actionMinimize->setText(tr("&Minimize to tray"));
  m_actionQuit->setText(tr("&Quit"));
  m_actionTrayQuit->setText(tr("&Quit"));
  //: %1 will be the replaced with the appname
  m_actionRestore->setText(tr("&Open %1").arg(kAppName));
  m_actionSettings->setText(tr("&Preferences"));
  m_actionStartCore->setText(tr("&Start"));
  m_actionRestartCore->setText(tr("Rest&art"));
  m_actionStopCore->setText(tr("S&top"));
  //: %1 will be the replaced with the appname
  m_actionAbout->setText(tr("About %1...").arg(kAppName));

  m_actionShowHelp->setText(tr("View &Help"));

  //: start / restart core shortcut
  m_actionStartCore->setShortcut(QKeySequence(tr("Ctrl+S")));
  m_actionRestartCore->setShortcut(QKeySequence(tr("Ctrl+S")));

  //: stop core shortcut
  m_actionStopCore->setShortcut(QKeySequence(tr("Ctrl+T")));

  if (deskflow::platform::isWindows()) {
    //: Quit shortcut
    m_actionQuit->setShortcut(QKeySequence(tr("Ctrl+Q")));
    m_actionTrayQuit->setShortcut(QKeySequence(tr("Ctrl+Q")));
  }
}

void MainWindow::showConfigureServer(const QString &message)
{
  ServerConfigDialog dialog(this, serverConfig());
  dialog.message(message);
  if ((dialog.exec() == QDialog::Accepted) && m_coreProcess.isStarted()) {
    m_coreProcess.restart();
  }
  updateDeviceOverview();
}

void MainWindow::showConfigureClient()
{
  ClientConfigDialog dialog(this);
  if ((dialog.exec() == QDialog::Accepted) && m_coreProcess.isStarted()) {
    m_coreProcess.restart();
  }
}

void MainWindow::secureSocket(bool secureSocket)
{
  m_secureSocket = secureSocket;
  updateSecurityIcon(m_statusBar->securityIconVisible());
}

void MainWindow::updateScreenName()
{
  const auto screenName = Settings::value(Settings::Core::ComputerName).toString();
  ui->lblComputerName->setText(screenName);
  ui->lineEditName->setText(screenName);
  m_serverConfig.updateServerName();
  updateDeviceOverview();
}

void MainWindow::showAndActivate()
{
  const auto wasVisible = isVisible();
#ifdef Q_OS_MACOS
  forceAppActive();
#endif
  showAndActivateWindow(*this);
  m_actionRestore->setVisible(false);
  m_actionMinimize->setVisible(true);
  if (!wasVisible)
    restoreWindow();
}

void MainWindow::showHostNameEditor()
{
  ui->lineEditName->show();
  ui->lblComputerName->hide();
  ui->btnEditName->hide();
  toggleCanRunCore(false);
  ui->lineEditName->setFocus();
}

void MainWindow::setHostName()
{
  ui->lineEditName->hide();
  ui->lblComputerName->show();
  ui->btnEditName->show();
  toggleCanRunCore(canRunCore());

  QString text = ui->lineEditName->text();
  const auto screenName = Settings::value(Settings::Core::ComputerName).toString();

  if (text == screenName)
    return;

  const bool isServer = ui->rbModeServer->isChecked();
  bool existingScreen = false;
  if (isServer)
    existingScreen = serverConfig().screenExists(text);

  if (!ui->lineEditName->hasAcceptableInput() || text.isEmpty() || existingScreen) {
    blockSignals(true);
    ui->lineEditName->setText(screenName);
    blockSignals(false);

    const auto title = tr("Invalid Screen Name");
    QString body;
    if (existingScreen) {
      body = tr("Screen name already exists");
    } else {
      body =
          tr("The name you have chosen is invalid.\n\n"
             "Valid names:\n"
             "• Use letters and numbers\n"
             "• May also use _ or -\n"
             "• Are between 1 and 255 characters");
    }
    QMessageBox::information(this, title, body);
    return;
  }

  ui->lblComputerName->setText(ui->lineEditName->text());
  Settings::setValue(Settings::Core::ComputerName, ui->lineEditName->text());
  if (isServer)
    serverConfig().updateServerName();
  applyConfig();
}

QString MainWindow::trustedFingerprintDatabase() const
{
  const bool isClient = m_coreProcess.mode() == CoreMode::Client;
  return isClient ? Settings::tlsTrustedServersDb() : Settings::tlsTrustedClientsDb();
}

bool MainWindow::generateCertificate()
{
  const auto certificate = Settings::value(Settings::Security::Certificate).toString();
  if (!QFile::exists(certificate) && !TlsUtility::generateCertificate()) {
    return false;
  }

  m_fingerprint = {QCryptographicHash::Sha256, TlsUtility::certFingerprint()};
  updateFingerprintButton();
  return true;
}

void MainWindow::serverClientsChanged(const QStringList &clients)
{
  if (m_coreProcess.mode() != CoreMode::Server || !m_coreProcess.isStarted())
    return;
  m_connectedClients = clients;
  m_statusBar->setServerClients(clients);
  updateDeviceOverview();
  updateConnectionSummary();
}

void MainWindow::daemonIpcClientConnectionFailed()
{
  if (deskflow::gui::messages::showDaemonOffline(this)) {
    m_coreProcess.retryDaemon();
  }
}

void MainWindow::toggleCanRunCore(bool enableButtons)
{
  const bool isStarted = m_coreProcess.isStarted();
  ui->btnToggleCore->setEnabled(enableButtons);
  ui->btnRestartCore->setEnabled(enableButtons && isStarted);
  m_actionStartCore->setEnabled(enableButtons);
  m_actionStopCore->setEnabled(enableButtons && isStarted);
}

void MainWindow::remoteHostChanged(const QString &newRemoteHost)
{
  m_coreProcess.setAddress(newRemoteHost);
  toggleCanRunCore(!newRemoteHost.isEmpty() && ui->rbModeClient->isChecked());
  if (newRemoteHost.isEmpty()) {
    Settings::setValue(Settings::Client::RemoteHost);
  } else {
    Settings::setValue(Settings::Client::RemoteHost, newRemoteHost);
  }
  updateDeviceOverview();
}

void MainWindow::updateIpLabel(const QStringList &addresses)
{
  updateDeviceOverview();
  const auto mode = m_coreProcess.mode();
  if (mode == CoreMode::None) {
    return;
  }

  static const auto colorText = QStringLiteral(R"(<span style="color:%1;">%2</span>)");
  const bool serverStarted = m_coreProcess.isStarted();
  const bool fixedIP = !Settings::value(Settings::Core::Interface).toString().isEmpty();

  if (!fixedIP && addresses.isEmpty() && !serverStarted || (serverStarted && m_serverStartSuggestedIP.isEmpty())) {
    ui->lblIpAddresses->setText(colorText.arg(palette().linkVisited().color().name(), tr("No IP Detected")));
    ui->lblIpAddresses->setToolTip(tr("Unable to detect an IP address. Check your network connection is active."));
    return;
  }

  QString labelText = fixedIP ? tr("Using IP: ") : tr("Suggested IP: ");
  QString toolTipText = tr("<p>If connecting via the hostname fails, try %1</p>");

  const bool filterIpList = (serverStarted || fixedIP);
  const QRegularExpression ipListFilter(filterIpList ? QStringLiteral("(%1)").arg(m_serverStartIPs.join("|")) : "");
  const QStringList ipList = addresses.filter(ipListFilter);

  bool IPValid = true;
  if (filterIpList && (m_serverStartSuggestedIP != m_currentIpAddress) || !ipList.contains(m_serverStartSuggestedIP)) {
    IPValid = !ipList.isEmpty();
  }

  if (IPValid) {
    m_currentIpAddress = ipList.first();
    labelText.append(m_currentIpAddress);
  } else {
    labelText.append(colorText.arg(palette().linkVisited().color().name(), m_serverStartSuggestedIP));
    toolTipText.append(tr("\nA bound IP is now invalid, you may need to restart the server."));
  }

  if (ipList.count() < 2 || fixedIP) {
    toolTipText = toolTipText.arg(tr("the suggested IP."));
  } else {
    toolTipText = toolTipText.arg(tr("one of the following IPs:<br/>%1").arg(ipList.join("<br/>")));
  }

  ui->lblIpAddresses->setText(labelText);
  ui->lblIpAddresses->setToolTip(mode == CoreMode::Server ? toolTipText : QString());
}

void MainWindow::updateTimeoutDelay(int newDelay)
{
  m_statusBar->setConnectionInterval(newDelay);
}

void MainWindow::setHelpFilePath()
{
  const QString appPath = QCoreApplication::applicationDirPath();
  auto buildPath = QString("%1/../docs/HelpMain.md").arg(appPath);
  auto installPath = QString("%1/../share/doc/%2/HelpMain.md").arg(appPath, kAppId);
  if (deskflow::platform::isMac()) {
    installPath = QString("%1/../Resources/docs/HelpMain.md").arg(appPath);
    buildPath = QString("%1/../../../../docs/HelpMain.md").arg(appPath);
  } else if (deskflow::platform::isWindows()) {
    installPath = QString("%1/docs/HelpMain.md").arg(appPath);
  }

  buildPath = QDir::cleanPath(buildPath);
  installPath = QDir::cleanPath(installPath);

  if (QFile::exists(installPath))
    m_helpPath = QUrl::fromLocalFile(installPath);
  else if (QFile::exists(buildPath))
    m_helpPath = QUrl::fromLocalFile(buildPath);
  else
    m_helpPath = kUrlWiki;
}

void MainWindow::showHelpViewer() const
{
  if (m_helpPath.isLocalFile()) {
    HelpDialog dialogHelp(this->centralWidget(), m_helpPath);
    dialogHelp.exec();
  } else {
    QDesktopServices::openUrl(m_helpPath);
  }
}

bool MainWindow::canRunCore() const
{
  const auto mode = m_coreProcess.mode();
  const bool isServer = mode == Settings::CoreMode::Server;
  const bool isClient = mode == Settings::CoreMode::Client;
  return ((isServer || isClient) && (isClient && !ui->lineHostname->text().isEmpty()) || isServer);
}
