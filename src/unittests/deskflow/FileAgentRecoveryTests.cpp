/*
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */
#include "FileAgentRecoveryTests.h"
#include "MockEventQueue.h"
#include "common/Settings.h"
#include "deskflow/FileTransferBridge.h"
#include "deskflow/ipc/CoreIpcServer.h"
#include "io/IStream.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QFileInfo>
#include <QUuid>
#include <utility>

#ifdef Q_OS_WIN
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#endif

using namespace deskflow;
using namespace deskflow::fileagent;

namespace {
// Observe actual queued UI notifications without opening the running core's
// named pipe. The individual tests flush constructor/availability messages
// before checking image-result notifications.
class IpcNotificationCounter : public QObject
{
public:
  int take(QObject *ipc)
  {
    QCoreApplication::sendPostedEvents(ipc, QEvent::MetaCall);
    return std::exchange(count, 0);
  }

protected:
  bool eventFilter(QObject *, QEvent *event) override
  {
    if (event->type() == QEvent::MetaCall)
      ++count;
    return false;
  }

private:
  int count = 0;
};

QJsonObject imageStatus(const QString &id)
{
  return {{QStringLiteral("id"), QStringLiteral("image-") + id}, {QStringLiteral("kind"), QStringLiteral("image")}};
}

class RecoveryEventQueue : public MockEventQueue
{
public:
  void addEvent(Event &&event) override
  {
    Event::deleteData(event);
  }
};

#ifdef Q_OS_WIN
class TransferStream : public deskflow::IStream
{
public:
  void write(const void *data, uint32_t size) override
  {
    const QByteArray packet(static_cast<const char *>(data), size);
    if (packet.startsWith("FCDT"))
      frames.push_back(packet.mid(8)); // Command and big-endian string length.
  }
  void close() override
  {
  }
  uint32_t read(void *, uint32_t) override
  {
    return 0;
  }
  void flush() override
  {
  }
  void shutdownInput() override
  {
  }
  void shutdownOutput() override
  {
  }
  void *getEventTarget() const override
  {
    return nullptr;
  }
  bool isReady() const override
  {
    return false;
  }
  uint32_t getSize() const override
  {
    return 0;
  }
  QList<QByteArray> frames;
};

// Exercise the real asynchronous transport without requiring a SYSTEM test
// runner or creating a user process. The opposite pipe ends belong to the test.
struct AgentPipes
{
  HANDLE agentInput = nullptr;
  HANDLE agentOutput = nullptr;
  std::unique_ptr<WindowsTransport> core;

  AgentPipes()
  {
    HANDLE input = nullptr, output = nullptr;
    if (CreatePipe(&input, &agentOutput, nullptr, 4096) && CreatePipe(&agentInput, &output, nullptr, 4096))
      core = std::make_unique<WindowsTransport>(input, output, WindowsTransport::Wake{});
    else if (input)
      CloseHandle(input);
  }
  ~AgentPipes()
  {
    if (agentInput)
      CloseHandle(agentInput);
    if (agentOutput)
      CloseHandle(agentOutput);
  }
};
#endif
} // namespace

void FileAgentRecoveryTests::initTestCase()
{
  QVERIFY(m_settings.isValid());
  m_originalSettings = Settings::settingsFile();
  Settings::setSettingsFile(m_settings.filePath("agent-recovery.conf"));
  Settings::setValue(Settings::Core::FileTransferEnabled, true);
  Settings::setValue(Settings::Security::TlsEnabled, true);
  Settings::setValue(Settings::Server::EnableClipboard, true);
}

void FileAgentRecoveryTests::cleanupTestCase()
{
  Settings::setSettingsFile(m_originalSettings);
}

void FileAgentRecoveryTests::failureRevokesOldTransferLifetime()
{
#ifdef Q_OS_WIN
  RecoveryEventQueue events;
  FileTransferBridge bridge(&events, nullptr, [](const auto &, bool) { return true; });
  AgentPipes pipes;
  QVERIFY(pipes.core);
  bridge.m_agent = std::move(pipes.core);
  bridge.m_system = true;
  bridge.m_agentReady = true;
  bridge.m_negotiated = true;
  bridge.m_active = true;
  bridge.m_generation = 7;
  bridge.m_receiveEpoch = 9;
  bridge.m_publication.begin(7, 40, QStringLiteral("old-transfer"));
  int withdrawals = 0;
  bridge.setReadyCallback([&] { ++withdrawals; });
  bridge.m_agent->stop();
  bridge.pumpAgent();
  QVERIFY(!bridge.available());
  QVERIFY(!bridge.m_active);
  QVERIFY(bridge.m_generation > 7);
  QVERIFY(bridge.m_receiveEpoch > 9);
  QVERIFY(!bridge.m_publication.accept(7, 41, 41, QStringLiteral("old-transfer")));
  QCOMPARE(withdrawals, 1);
  bridge.pumpAgent();
  QCOMPARE(withdrawals, 1);
#else
  QSKIP("Windows agent recovery");
#endif
}

void FileAgentRecoveryTests::failedTransportIsReleasedBeforeRetry()
{
#ifdef Q_OS_WIN
  RecoveryEventQueue events;
  FileTransferBridge bridge(&events, nullptr, [](const auto &, bool) { return true; });
  AgentPipes pipes;
  QVERIFY(pipes.core);
  bridge.m_system = true;
  bridge.m_agent = std::move(pipes.core);
  bridge.m_agent->stop();
  QElapsedTimer elapsed;
  elapsed.start();
  bridge.pumpAgent();
  QVERIFY(elapsed.elapsed() < 200);
  QVERIFY(!bridge.m_agent);
  // Timer/wake bursts cannot immediately start another process attempt.
  for (int i = 0; i < 50; ++i)
    bridge.pumpAgent();
  QVERIFY(!bridge.m_agent);
#else
  QSKIP("Windows agent recovery");
#endif
}

void FileAgentRecoveryTests::unavailableAgentDoesNotReplayPendingClipboard()
{
#ifdef Q_OS_WIN
  RecoveryEventQueue events;
  FileTransferBridge bridge(&events, nullptr, [](const auto &, bool) { return true; });
  AgentPipes pipes;
  QVERIFY(pipes.core);
  bridge.m_system = true;
  bridge.m_agent = std::move(pipes.core);
  Message oldCopy{Type::SourceClipboardFiles};
  oldCopy.sourceRevision = 9;
  oldCopy.sequence = 42;
  oldCopy.roots = {QStringLiteral("C:/fixture/old-copy")};
  bridge.m_pendingSource = oldCopy;
  QVERIFY(bridge.m_sourceLifetime.accept(oldCopy, 42, false, 0));
  bridge.m_agent->stop();
  bridge.pumpAgent();
  QVERIFY(!bridge.m_pendingSource);
  Message newCopy{Type::SourceClipboardFiles};
  newCopy.sourceRevision = 1;
  newCopy.sequence = 43;
  newCopy.roots = {QStringLiteral("C:/fixture/new-copy")};
  QVERIFY(bridge.m_sourceLifetime.accept(newCopy, 43, false, 0));
#else
  QSKIP("Windows agent recovery");
#endif
}

void FileAgentRecoveryTests::retryWaitsForDeadlineAndBacksOff()
{
#ifdef Q_OS_WIN
  RecoveryEventQueue events;
  FileTransferBridge bridge(&events, nullptr, [](const auto &, bool) { return true; });
  bridge.m_system = true;
  for (int attempt = 0; attempt < 8; ++attempt) {
    AgentPipes pipes;
    QVERIFY(pipes.core);
    bridge.m_agent = std::move(pipes.core);
    bridge.m_agentStarted = std::chrono::steady_clock::now();
    bridge.m_agent->stop();
    const auto before = std::chrono::steady_clock::now();
    bridge.pumpAgent();
    QVERIFY(!bridge.m_agent);
    const auto delay = bridge.m_agentRetryAt - before;
    QVERIFY(delay >= std::chrono::seconds(attempt == 0 ? 1 : 2));
    QVERIFY(delay < std::chrono::seconds(31));
    bridge.pumpAgent();
    QVERIFY(!bridge.m_agent);
  }
  // Advance the deadline without sleeps. The real launch still happens on its
  // worker and will reject this ordinary-user test process without spawning.
  const auto retryAt = std::chrono::steady_clock::now();
  bridge.m_agentRetryAt = retryAt;
  bridge.pumpAgent();
  QVERIFY(bridge.m_agentStarted >= retryAt);
#else
  QSKIP("Windows agent recovery");
#endif
}

void FileAgentRecoveryTests::replacementReadyRestoresCapability()
{
#ifdef Q_OS_WIN
  RecoveryEventQueue events;
  FileTransferBridge bridge(&events, nullptr, [](const auto &, bool) { return true; });
  bridge.m_system = true;
  AgentPipes failed;
  QVERIFY(failed.core);
  bridge.m_agent = std::move(failed.core);
  bridge.m_agent->stop();
  bridge.pumpAgent();
  QVERIFY(!bridge.available());
  const auto generation = bridge.m_generation;
  const auto epoch = bridge.m_receiveEpoch;
  AgentPipes replacement;
  QVERIFY(replacement.core);
  bridge.m_agent = std::move(replacement.core);
  bridge.m_agentStarted = std::chrono::steady_clock::now();
  int ready = 0;
  bridge.setReadyCallback([&] {
    if (bridge.available())
      ++ready;
  });
  const auto message = encode(Message{Type::Ready});
  DWORD written = 0;
  QVERIFY(WriteFile(replacement.agentOutput, message.constData(), DWORD(message.size()), &written, nullptr));
  QCOMPARE(written, DWORD(message.size()));
  QTRY_VERIFY_WITH_TIMEOUT(
      ([&] {
        bridge.pumpAgent();
        return bridge.available();
      })(),
      1000
  );
  QCOMPARE(ready, 1);
  QVERIFY(!bridge.m_negotiated);
  QVERIFY(!bridge.active());
  QCOMPARE(bridge.m_generation, generation);
  QCOMPARE(bridge.m_receiveEpoch, epoch);
  QVERIFY(!bridge.m_pendingSource);
  bridge.setNegotiated(true);
  QVERIFY(bridge.m_negotiated);
#else
  QSKIP("Windows agent recovery");
#endif
}

void FileAgentRecoveryTests::readyTimeoutRevokesAndSchedulesRetry()
{
#ifdef Q_OS_WIN
  RecoveryEventQueue events;
  FileTransferBridge bridge(&events, nullptr, [](const auto &, bool) { return true; });
  AgentPipes pipes;
  QVERIFY(pipes.core);
  bridge.m_system = true;
  bridge.m_agent = std::move(pipes.core);
  bridge.m_agentStarted = std::chrono::steady_clock::now() - std::chrono::seconds(11);
  bridge.pumpAgent();
  QVERIFY(!bridge.m_agent);
  QVERIFY(!bridge.available());
  QVERIFY(bridge.m_agentRetryAt > std::chrono::steady_clock::now());
#else
  QSKIP("Windows agent recovery");
#endif
}

void FileAgentRecoveryTests::disabledSharingStopsRetry()
{
#ifdef Q_OS_WIN
  RecoveryEventQueue events;
  FileTransferBridge bridge(&events, nullptr, [](const auto &, bool) { return true; });
  AgentPipes pipes;
  QVERIFY(pipes.core);
  bridge.m_system = true;
  bridge.m_agent = std::move(pipes.core);
  bridge.m_agentReady = true;
  Settings::setValue(Settings::Core::FileTransferEnabled, false);
  bridge.pumpAgent();
  const bool stopped = !bridge.m_agent && !bridge.available();
  bridge.m_agentRetryAt = std::chrono::steady_clock::now();
  bridge.pumpAgent();
  const bool remainsStopped = !bridge.m_agent;
  Settings::setValue(Settings::Core::FileTransferEnabled, true);
  QVERIFY(stopped);
  QVERIFY(remainsStopped);
#else
  QSKIP("Windows agent recovery");
#endif
}

void FileAgentRecoveryTests::desktopReplacementBeforePump_data()
{
  QTest::addColumn<bool>("cancelOld");
  QTest::addColumn<bool>("reuseId");
  QTest::newRow("completed-but-unpublished") << false << false;
  QTest::newRow("deliver-old-abort") << true << false;
  QTest::newRow("never-abort-current-id") << true << true;
}

void FileAgentRecoveryTests::desktopReplacementBeforePump()
{
#ifdef Q_OS_WIN
  QFETCH(bool, cancelOld);
  QFETCH(bool, reuseId);
  QTemporaryDir source;
  QTemporaryDir cache;
  QVERIFY(cache.isValid());
  QVERIFY(source.isValid());
  QList<QByteArray> batches[2];
  for (int i = 0; i < 2; ++i) {
    const auto path = source.filePath(i == 0 ? "old" : "new");
    QVERIFY(QDir().mkdir(path));
    FileTransferSession sender({[&](const QByteArray &frame) { batches[i].append(frame); }}, source.path());
    sender.startSend({path});
    QTRY_VERIFY_WITH_TIMEOUT((sender.pump(), batches[i].size() == 3), 2000);
  }
  const auto oldId = batches[0].front().mid(6, 16);
  if (reuseId) {
    for (auto &frame : batches[1])
      frame.replace(6, 16, oldId);
  }
  const auto newId = batches[1].front().mid(6, 16);

  RecoveryEventQueue events;
  TransferStream stream;
  QStringList published;
  FileTransferBridge bridge(&events, &stream, [&](const QStringList &paths, bool) {
    published.append(QFileInfo(paths.front()).fileName());
    return true;
  });
  const auto original = Settings::value(Settings::Core::FileTransferCachePath);
  Settings::setValue(Settings::Core::FileTransferCachePath, cache.path());
  bridge.setNegotiated(true);
  Settings::setValue(Settings::Core::FileTransferCachePath, original);
  QVERIFY(bridge.m_session);
  const auto sequence = FileTransferBridge::clipboardSequence(); // No native clipboard writes.
  if (cancelOld) {
    bridge.dispatchReceived(batches[0].front(), sequence);
    QTRY_VERIFY_WITH_TIMEOUT((bridge.tick(), !stream.frames.isEmpty()), 2000);
    stream.frames.clear();
    bridge.cancel(QStringLiteral("Cancel old copy"));
  } else {
    for (const auto &frame : batches[0])
      bridge.dispatchReceived(frame, sequence);
  }

  // Both commands run on the worker in order. The host has already accepted
  // the next Begin when it pumps the old publication or cancellation.
  for (const auto &frame : batches[1])
    bridge.dispatchReceived(frame, sequence);
  const auto finalAck = [&] {
    bridge.tick();
    return !stream.frames.isEmpty() && stream.frames.back().mid(6, 16) == newId &&
           quint8(stream.frames.back()[5]) == 6 && quint8(stream.frames.back()[25]) == 2;
  };
  QTRY_VERIFY_WITH_TIMEOUT(finalAck(), 3000);
  QCOMPARE(published, QStringList{"new"});
  int aborts = 0;
  int acknowledgements = 0;
  for (const auto &frame : stream.frames) {
    if (quint8(frame[5]) == 7) {
      QCOMPARE(frame.mid(6, 16), oldId);
      ++aborts;
    } else {
      QCOMPARE(quint8(frame[5]), quint8(6));
      QCOMPARE(frame.mid(6, 16), newId);
      ++acknowledgements;
    }
  }
  QCOMPARE(aborts, cancelOld && !reuseId ? 1 : 0);
  QCOMPARE(acknowledgements, 3);
#else
  QSKIP("Windows desktop file transfer");
#endif
}

void FileAgentRecoveryTests::imageResultsIgnoreOldAndDuplicateReplies()
{
#ifdef Q_OS_WIN
  core::ipc::CoreIpcServer ipc(nullptr); // Never listen on the real core pipe.
  IpcNotificationCounter notifications;
  ipc.installEventFilter(&notifications);
  RecoveryEventQueue events;
  FileTransferBridge bridge(&events, nullptr, [](const auto &, bool) { return true; });
  AgentPipes pipes;
  QVERIFY(pipes.core);
  bridge.m_system = true;
  bridge.m_agent = std::move(pipes.core);
  bridge.m_agentReady = true;
  bridge.m_negotiated = true;
  const auto oldId = QUuid::createUuid().toString(QUuid::WithoutBraces);
  const auto newId = QUuid::createUuid().toString(QUuid::WithoutBraces);
  const auto nativeSequence = FileTransferBridge::clipboardSequence(); // Read-only.
  if (!nativeSequence)
    QSKIP("No native clipboard sequence is available");
  QVERIFY(FileTransferBridge::prepareClipboardImage(imageStatus(oldId)));
  QVERIFY(FileTransferBridge::prepareClipboardImage(imageStatus(newId)));
  QCOMPARE(bridge.m_imageStatus, imageStatus(newId));
  notifications.take(&ipc);
  bridge.imageResult(oldId, nativeSequence, QStringLiteral("ready"), {});
  QCOMPARE(bridge.m_imageStatus, imageStatus(newId));
  QCOMPARE(notifications.take(&ipc), 0);

  // Exercise the real anonymous pipe, protocol decoder and pumpAgent branch;
  // the fake agent never reads or writes the native clipboard.
  Message ready{Type::ImageResult};
  ready.id = newId;
  ready.sequence = nativeSequence;
  ready.text = QStringLiteral("ready");
  const auto wire = encode(ready);
  QVERIFY(!wire.isEmpty());
  DWORD written = 0;
  QVERIFY(WriteFile(pipes.agentOutput, wire.constData(), DWORD(wire.size()), &written, nullptr));
  QCOMPARE(written, DWORD(wire.size()));
  QTRY_VERIFY_WITH_TIMEOUT(
      ([&] {
        bridge.pumpAgent();
        return bridge.m_imageStatus.isEmpty();
      })(),
      1000
  );
  if (FileTransferBridge::clipboardSequence() != nativeSequence)
    QSKIP("The user's clipboard changed during this read-only sequence check");
  QCOMPARE(notifications.take(&ipc), 1);
  bridge.imageResult(newId, nativeSequence, QStringLiteral("ready"), {});
  QCOMPARE(notifications.take(&ipc), 0); // Duplicate success cannot refresh green.
#else
  QSKIP("Windows image agent integration");
#endif
}

void FileAgentRecoveryTests::imageResultsRequireCurrentClipboard()
{
#ifdef Q_OS_WIN
  core::ipc::CoreIpcServer ipc(nullptr);
  IpcNotificationCounter notifications;
  ipc.installEventFilter(&notifications);
  RecoveryEventQueue events;
  FileTransferBridge bridge(&events, nullptr, [](const auto &, bool) { return true; });
  AgentPipes pipes;
  QVERIFY(pipes.core);
  bridge.m_system = true;
  bridge.m_agent = std::move(pipes.core);
  bridge.m_agentReady = true;
  bridge.m_negotiated = true;
  const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
  QVERIFY(FileTransferBridge::prepareClipboardImage(imageStatus(id)));
  QCOMPARE(bridge.m_imageStatus, imageStatus(id));
  notifications.take(&ipc);
  const auto current = FileTransferBridge::clipboardSequence();
  const auto stale = current == 1 ? quint32(2) : quint32(1);
  bridge.imageResult(id, stale, QStringLiteral("ready"), {});
  QVERIFY(bridge.m_imageStatus.isEmpty());
  // Terminate the old spinner as cancelled; never announce stale readiness.
  QCOMPARE(notifications.take(&ipc), 1);
  bridge.imageResult(id, current, QStringLiteral("ready"), {});
  QCOMPARE(notifications.take(&ipc), 0);
#else
  QSKIP("Windows image agent integration");
#endif
}

void FileAgentRecoveryTests::newerImageOnAnotherBridgeRevokesOldResult()
{
#ifdef Q_OS_WIN
  core::ipc::CoreIpcServer ipc(nullptr);
  IpcNotificationCounter notifications;
  ipc.installEventFilter(&notifications);
  RecoveryEventQueue events;
  FileTransferBridge oldBridge(&events, nullptr, [](const auto &, bool) { return true; });
  FileTransferBridge newBridge(&events, nullptr, [](const auto &, bool) { return true; });
  AgentPipes oldPipes, newPipes;
  QVERIFY(oldPipes.core && newPipes.core);
  oldBridge.m_system = newBridge.m_system = true;
  oldBridge.m_agent = std::move(oldPipes.core);
  newBridge.m_agent = std::move(newPipes.core);
  oldBridge.m_agentReady = newBridge.m_agentReady = true;
  oldBridge.m_negotiated = newBridge.m_negotiated = true;
  const auto oldId = QUuid::createUuid().toString(QUuid::WithoutBraces);
  const auto newId = QUuid::createUuid().toString(QUuid::WithoutBraces);
  QVERIFY(FileTransferBridge::prepareClipboardImage(imageStatus(oldId)));
  QCOMPARE(oldBridge.m_imageStatus, imageStatus(oldId));
  // Make the next publication choose the replacement bridge without first
  // cancelling the old request, modelling a queued reply from an older peer.
  oldBridge.m_negotiated = false;
  QVERIFY(FileTransferBridge::prepareClipboardImage(imageStatus(newId)));
  QCOMPARE(newBridge.m_imageStatus, imageStatus(newId));
  notifications.take(&ipc);
  oldBridge.imageResult(oldId, FileTransferBridge::clipboardSequence(), QStringLiteral("ready"), {});
  QVERIFY(oldBridge.m_imageStatus.isEmpty());
  QCOMPARE(newBridge.m_imageStatus, imageStatus(newId));
  QCOMPARE(notifications.take(&ipc), 0);
#else
  QSKIP("Windows image agent integration");
#endif
}

void FileAgentRecoveryTests::clipboardChangeDistinguishesRemoteOwnership_data()
{
  QTest::addColumn<bool>("local");
  QTest::addColumn<bool>("activeFile");
  QTest::newRow("local-agent-notification-keeps-current-transfer") << true << true;
  QTest::newRow("remote-ambiguous-ownership-keeps-active-file") << false << true;
  QTest::newRow("remote-copy-revokes-png-without-active-file") << false << false;
}

void FileAgentRecoveryTests::clipboardChangeDistinguishesRemoteOwnership()
{
#ifdef Q_OS_WIN
  QFETCH(bool, local);
  QFETCH(bool, activeFile);
  RecoveryEventQueue events;
  FileTransferBridge bridge(&events, nullptr, [](const auto &, bool) { return true; });
  AgentPipes pipes;
  QVERIFY(pipes.core);
  bridge.m_system = true;
  bridge.m_agent = std::move(pipes.core);
  bridge.m_agentReady = true;
  bridge.m_negotiated = true;
  const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
  QVERIFY(FileTransferBridge::prepareClipboardImage(imageStatus(id)));
  const auto sequence = FileTransferBridge::clipboardSequence(); // Read-only.
  bridge.m_clipboardSequence = sequence;
  bridge.m_active = activeFile;
  const auto generation = bridge.m_generation;
  bridge.sourceClipboardChanged(
      local ? FileTransferBridge::ClipboardChange::Local : FileTransferBridge::ClipboardChange::Remote
  );
  if (FileTransferBridge::clipboardSequence() != sequence)
    QSKIP("Native clipboard changed externally during the read-only test");
  if (activeFile) {
    // CCLP has no copy token, so it may belong to this agent-started file copy.
    QVERIFY(bridge.m_active);
    QCOMPARE(bridge.m_generation, generation);
    if (local)
      QCOMPARE(bridge.m_imageStatus, imageStatus(id));
    else
      QVERIFY(bridge.m_imageStatus.isEmpty());
  } else {
    QVERIFY(!bridge.m_active);
    QVERIFY(bridge.m_generation > generation);
    QVERIFY(bridge.m_imageStatus.isEmpty());
    bridge.imageResult(id, sequence, QStringLiteral("ready"), {});
    QVERIFY(bridge.m_imageStatus.isEmpty());
  }
#else
  QSKIP("Windows image agent integration");
#endif
}

void FileAgentRecoveryTests::imageCancellationRevokesLateSuccess_data()
{
  QTest::addColumn<QString>("reason");
  QTest::newRow("agent-failure") << QStringLiteral("agent-failure");
  QTest::newRow("disconnect") << QStringLiteral("disconnect");
  QTest::newRow("user-cancel") << QStringLiteral("user-cancel");
  QTest::newRow("sharing-disabled") << QStringLiteral("sharing-disabled");
  QTest::newRow("new-copy") << QStringLiteral("new-copy");
}

void FileAgentRecoveryTests::imageCancellationRevokesLateSuccess()
{
#ifdef Q_OS_WIN
  QFETCH(QString, reason);
  core::ipc::CoreIpcServer ipc(nullptr);
  IpcNotificationCounter notifications;
  ipc.installEventFilter(&notifications);
  RecoveryEventQueue events;
  FileTransferBridge bridge(&events, nullptr, [](const auto &, bool) { return true; });
  AgentPipes pipes;
  QVERIFY(pipes.core);
  bridge.m_system = true;
  bridge.m_agent = std::move(pipes.core);
  bridge.m_agentReady = true;
  bridge.m_negotiated = true;
  const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
  QVERIFY(FileTransferBridge::prepareClipboardImage(imageStatus(id)));
  QCOMPARE(bridge.m_imageStatus, imageStatus(id));
  notifications.take(&ipc);
  if (reason == QStringLiteral("agent-failure")) {
    bridge.m_agent->stop();
    bridge.pumpAgent();
  } else if (reason == QStringLiteral("disconnect")) {
    bridge.setNegotiated(false);
  } else if (reason == QStringLiteral("user-cancel")) {
    FileTransferBridge::requestCancelAll();
    bridge.tick();
  } else if (reason == QStringLiteral("new-copy")) {
    bridge.m_clipboardSequence = FileTransferBridge::clipboardSequence() + 1;
    bridge.sourceClipboardChanged();
  } else {
    Settings::setValue(Settings::Core::FileTransferEnabled, false);
    bridge.pumpAgent();
    Settings::setValue(Settings::Core::FileTransferEnabled, true);
  }
  QVERIFY(bridge.m_imageStatus.isEmpty());
  QVERIFY(notifications.take(&ipc) > 0); // Cancellation/availability was announced.
  bridge.imageResult(id, FileTransferBridge::clipboardSequence(), QStringLiteral("ready"), {});
  QCOMPARE(notifications.take(&ipc), 0);
  QVERIFY(bridge.m_imageStatus.isEmpty());
#else
  QSKIP("Windows image agent integration");
#endif
}

QTEST_GUILESS_MAIN(FileAgentRecoveryTests)
