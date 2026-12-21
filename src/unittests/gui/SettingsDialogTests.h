/*
 * SPDX-FileCopyrightText: (C) 2026 Deskflow FileCopy contributors
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "gui/WindowsLoginStartup.h"
#include <QTemporaryDir>
#include <QTest>

class SettingsDialogTests : public QObject
{
  Q_OBJECT
private Q_SLOTS:
  void initTestCase();
  void init();
  void cleanupTestCase();
  void transferShortcutSelectsSupportedPage();
  void fullControlEntryPreservesSettingsAndTranslates();
  void serviceTogglePreservesStagedTls();
  void restoreDefaultsKeepsWindowChoicesIndependent();
  void resetRestoresStoredPreferences_data();
  void resetRestoresStoredPreferences();
  void cancelDoesNotSaveEdits();
  void saveAppliesStagedPreferences();
  void saveLanguageAppliesTranslation();
  void saveRestartPolicy_data();
  void saveRestartPolicy();
  void regenerateCertificateAtSamePathRequiresRestart();
  void cacheEditsAreStagedUntilSave_data();
  void cacheEditsAreStagedUntilSave();
  void cacheCleanupSchedule();
  void cacheCleanupTranslations();
  void localizedHelpNavigation();
  void localizedAboutUsesPackageVersion();
  void loginStartupOptionAppearsOnWindows();
  void loginStartupShortcutUsesIsolatedFolder();
  void loginStartupRejectsForeignShortcut();
  void loginStartupEditsAreStagedUntilSave();
  void loginStartupRepairsOldInstallation();

private:
  deskflow::gui::WindowsLoginStartup isolatedStartup() const;
  QTemporaryDir m_temp;
  QString m_seedFile;
  QByteArray m_previousConfigHome;
  QByteArray m_previousStateHome;
  bool m_seedCreated = false;
};
