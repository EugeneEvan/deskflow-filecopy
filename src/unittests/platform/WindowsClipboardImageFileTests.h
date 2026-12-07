/*
 * SPDX-FileCopyrightText: (C) 2026 Deskflow FileCopy contributors
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */
#pragma once
#include "base/Log.h"
#include <QTest>

class WindowsClipboardImageFileTests : public QObject
{
  Q_OBJECT
private Q_SLOTS:
  void encodesPixels_data();
  void encodesPixels();
  void compressesScreenshotLosslessly();
  void rejectsInvalidImages();
  void publishesImageAndFile();
  void changedClipboardIsNotOverwritten();
  void copiedFilesAreNotOverwrittenByImage();
  void conversionReleasesClipboardAndRejectsNewFiles();
  void cancelledRequestDoesNotPublish();
  void replacementRequestWins();
  void failedPngKeepsImage();

private:
  Log m_log;
};
