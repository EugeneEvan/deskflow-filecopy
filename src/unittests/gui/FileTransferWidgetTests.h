/*
 * SPDX-FileCopyrightText: (C) 2026 Deskflow FileCopy contributors
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QTest>

class FileTransferWidgetTests : public QObject
{
  Q_OBJECT
private Q_SLOTS:
  void idleAndDisabledShowInstructions();
  void cancelWaitsForStateChange();
  void terminalStatesUpdatePresentationAndCache();
  void agentAvailabilityRecoversWithoutStaleSuccess();
  void agentRecoveryAfterCoreDisconnectClearsWarning();
  void agentRecoveryPreservesFailedTransfer();
  void invalidatedClipboardDoesNotReplayOldSuccess();
  void stoppedCoreInterruptsActiveTransfer();
  void unknownFileTotalIsNotShownAsZero();
  void confirmationMustArriveBeforeFullProgress();
  void stoppedProgressExpiresSpeedEstimate();
  void invalidStatusKeepsCurrentTransfer();
  void errorsArePlainText();
  void imageTransferHidesFileControls();
  void imageCompletionDoesNotRefreshFileCache();
  void pngImageCompletionRefreshesFileCache();
  void imageTransferSurvivesFileAgentAvailabilityChanges();
  void imageFailurePreservesDetails();
  void imageFailureCodesHaveHelpfulDetails_data();
  void imageFailureCodesHaveHelpfulDetails();
  void imageUnknownSizeHidesByteCounts();
  void stoppedCoreInterruptsImageTransfer();
};
