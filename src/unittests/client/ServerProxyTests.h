/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "arch/Arch.h"
#include "base/Log.h"

#include <QObject>
#include <QTemporaryDir>

class ServerProxyTests : public QObject
{
  Q_OBJECT

private Q_SLOTS:
  void initTestCase();
  void cleanupTestCase();
  void failedInterfaceBindingReleasesSocket();
  void handleKeepAliveAlarm_timeout_queuesDisconnectRequest();
  void handleData_incompleteMessage_queuesDisconnectRequest();
  void parseHandshakeMessage_protocolError_queuesRefusalRequest();
  void fileCopyOptionsRequireMatchingCapability();
  void fileCopyDisabledDoesNotSendHello();
  void fileCopyAcknowledgmentUsesMessageParser();
  void withdrawnFileCopyIgnoresLateFrames();
  void unavailableFileAgentIgnoresPendingAcknowledgment();
  void receivedFilesReplaceOwnedClipboard_data();
  void receivedFilesReplaceOwnedClipboard();
  void alreadyPublishedFilesReplaceOwnedClipboard();
  void activeClientPrefetchesImages_data();
  void activeClientPrefetchesImages();
  void serverPrefetchesImages_data();
  void serverPrefetchesImages();
  void clipboardUpdateFromPreviousOwnerIsIgnored();
  void filePrefetchReadsClipboardOnce_data();
  void filePrefetchReadsClipboardOnce();
  void newCopyDiscardsQueuedImages_data();
  void newCopyDiscardsQueuedImages();
  void largeClipboardYieldsToControlTraffic_data();
  void largeClipboardYieldsToControlTraffic();
  void cancelledClipboardCannotResumeAfterDrain();
  void reconnectedProxyDiscardsOldQueuedImage();
  void remoteGrabRespectsClipboardSequence_data();
  void remoteGrabRespectsClipboardSequence();
  void remoteFileBeginSurvivesQueuedOwnership_data();
  void remoteFileBeginSurvivesQueuedOwnership();

private:
  Arch m_arch;
  Log m_log;
  QTemporaryDir m_settingsDirectory;
  QString m_originalSettings;
};
