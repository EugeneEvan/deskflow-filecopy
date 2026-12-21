/*
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */
#include "FileAgentProtocolTests.h"
#include "deskflow/FileAgentProtocol.h"
#include "deskflow/WindowsFileAgentTransport.h"
#include <QElapsedTimer>
#include <QSemaphore>

#ifdef Q_OS_WIN
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#endif

using namespace deskflow::fileagent;

void FileAgentProtocolTests::fragmentedFrames()
{
  Message message{Type::Cancel};
  message.generation = 17;
  message.text = QStringLiteral("Clipboard changed");
  const auto wire = encode(message);
  Decoder decoder;
  std::vector<Message> messages;
  for (const auto byte : wire)
    QVERIFY(decoder.append(QByteArray(1, byte), messages));
  QCOMPARE(messages.size(), size_t(1));
  QCOMPARE(messages.front().generation, quint64(17));
  QCOMPARE(messages.front().text, QStringLiteral("Clipboard changed"));
  QVERIFY(decoder.complete());
  messages.clear();
  QVERIFY(decoder.append(wire + wire, messages));
  QCOMPARE(messages.size(), size_t(2));
}

void FileAgentProtocolTests::rejectsUnboundedAndUnknownMessages()
{
  for (const auto &bytes :
       {QByteArray::fromHex("ffffffff"), QByteArray::fromHex("00000000"), QByteArray::fromHex("0000000201ff")}) {
    Decoder decoder;
    std::vector<Message> messages;
    QVERIFY(!decoder.append(bytes, messages));
  }
  Decoder decoder;
  std::vector<Message> messages;
  QVERIFY(decoder.append(QByteArray::fromHex("0000000201"), messages));
  QVERIFY(!decoder.complete()); // EOF in a frame is not a clean shutdown.
}

void FileAgentProtocolTests::rejectsInvalidProgress()
{
  Message message{Type::Progress};
  message.progress.state = static_cast<deskflow::FileTransferSession::State>(255);
  QVERIFY(encode(message).isEmpty());
  message.progress.state = deskflow::FileTransferSession::State::Sending;
  message.progress.doneBytes = 2;
  message.progress.totalBytes = 1;
  QVERIFY(encode(message).isEmpty());
}

void FileAgentProtocolTests::limitsByteProgressButDeliversTransitionsImmediately()
{
  using namespace std::chrono_literals;
  using Session = deskflow::FileTransferSession;
  using enum Session::State;
  ProgressThrottle throttle;
  const auto start = std::chrono::steady_clock::time_point{};
  Session::Progress update{Sending};
  update.id = QStringLiteral("first");
  QVERIFY(throttle.accept(1, update, start));
  QVERIFY(!throttle.accept(1, update, start + 149ms));
  QVERIFY(throttle.accept(1, update, start + 150ms));
  QVERIFY(throttle.accept(2, update, start + 151ms));
  update.id = QStringLiteral("second");
  QVERIFY(throttle.accept(2, update, start + 152ms));
  update.state = Receiving;
  QVERIFY(throttle.accept(2, update, start + 153ms));
  QVERIFY(!throttle.accept(2, update, start + 154ms));
  for (const auto state : {Ready, Completed, Cancelled, Failed, Preparing}) {
    update.state = state;
    QVERIFY(throttle.accept(2, update, start + 155ms));
  }
  update.state = Sending;
  int reports = 0;
  for (int i = 0; i < 1600; ++i) {
    update.doneBytes += 65536;
    if (throttle.accept(3, update, start + 1s + i * 625us))
      ++reports;
  }
  QCOMPARE(reports, 7);
}

void FileAgentProtocolTests::publicationLifetime()
{
  PublicationLifetime lifetime;
  lifetime.begin(7, 41, QStringLiteral("transfer"));
  QVERIFY(!lifetime.accept(6, 41, 42, QStringLiteral("transfer")));
  QVERIFY(!lifetime.accept(7, 41, 42, QStringLiteral("another")));
  QVERIFY(!lifetime.accept(7, 41, 43, QStringLiteral("transfer")));
  QVERIFY(lifetime.accept(7, 42, 42, QStringLiteral("transfer")));
  lifetime.cancel();
  QVERIFY(!lifetime.accept(7, 42, 42, QStringLiteral("transfer")));
  lifetime.begin(8, 55, QStringLiteral("new"));
  QVERIFY(!lifetime.accept(7, 42, 42, QStringLiteral("transfer")));
  // A replacement Begin can arrive before the previous Cancelled callback,
  // with no intervening change to the user's native clipboard sequence.
  lifetime.begin(9, 55, QStringLiteral("replacement"));
  QVERIFY(!lifetime.accept(8, 56, 56, QStringLiteral("new")));
  QVERIFY(lifetime.accept(9, 56, 56, QStringLiteral("replacement")));
}

void FileAgentProtocolTests::sourceNotifications()
{
  SourceClipboardTracker tracker;
  tracker.published(40);
  const QStringList files{QStringLiteral("D:/fixture/source")};
  auto update = tracker.observe(41, false, files);
  QVERIFY(update);
  QCOMPARE(update->type, Type::SourceClipboardFiles);
  QCOMPARE(update->sequence, quint32(41));
  QCOMPARE(update->roots, files);
  QVERIFY(tracker.matches(update->sourceRevision, 41, 41, files));
  QVERIFY(!tracker.observe(41, false, files));
  Message decoded{Type::Ready};
  QVERIFY(decode(encode(*update).mid(4), decoded));
  QCOMPARE(decoded.sourceRevision, update->sourceRevision);
  QCOMPARE(decoded.roots, files);
  // A received batch is marked before its native notification is delivered.
  tracker.published(42);
  QVERIFY(!tracker.observe(42, true, files));
  QVERIFY(!tracker.observe(43, true, files));
  QVERIFY(!tracker.matches(update->sourceRevision, 41, 43, files));
  QVERIFY(!tracker.observe(0, false, files));
  auto next = tracker.observe(44, false, files);
  QVERIFY(next);
  QVERIFY(next->sourceRevision > update->sourceRevision);
}

void FileAgentProtocolTests::sourceChangesInvalidatePendingStart()
{
  SourceClipboardTracker tracker;
  tracker.published(70);
  const QStringList a{QStringLiteral("D:/fixture/a")};
  const QStringList b{QStringLiteral("D:/fixture/b")};
  const auto first = tracker.observe(71, false, a);
  QVERIFY(first);
  // Selecting text or clearing the clipboard revokes a queued file start.
  const auto cleared = tracker.observe(72, false, {});
  QVERIFY(cleared);
  QCOMPARE(cleared->type, Type::SourceChanged);
  QVERIFY(cleared->roots.isEmpty());
  QVERIFY(!tracker.matches(first->sourceRevision, 71, 72, a));
  const auto second = tracker.observe(73, false, b);
  QVERIFY(second);
  QVERIFY(!tracker.matches(first->sourceRevision, 71, 73, a));
  QVERIFY(!tracker.matches(second->sourceRevision, 73, 74, b));
  QVERIFY(!tracker.matches(second->sourceRevision, 73, 73, a));
  QVERIFY(tracker.matches(second->sourceRevision, 73, 73, b));
}

void FileAgentProtocolTests::sourceLifetimeRejectsLateNotifications()
{
  SourceNotificationLifetime lifetime;
  Message files{Type::SourceClipboardFiles};
  files.sourceRevision = 1;
  files.sequence = 101;
  files.roots = {QStringLiteral("D:/fixture/a")};
  QVERIFY(lifetime.accept(files, 101, false, 0));
  QVERIFY(!lifetime.accept(files, 101, false, 0));
  Message clear{Type::SourceChanged};
  clear.sourceRevision = 3;
  clear.sequence = 103;
  QVERIFY(lifetime.accept(clear, 103, true, 101));
  files.sourceRevision = 2;
  files.sequence = 102;
  QVERIFY(!lifetime.accept(files, 103, false, 0));
  files.sourceRevision = 4;
  files.sequence = 104;
  QVERIFY(!lifetime.accept(files, 105, false, 0));
  // A newer incoming Begin already claimed this exact native clipboard.
  files.sourceRevision = 5;
  files.sequence = 105;
  QVERIFY(!lifetime.accept(files, 105, true, 105));
  // A genuinely newer local copy cancels that receiving generation.
  files.sourceRevision = 6;
  files.sequence = 106;
  QVERIFY(lifetime.accept(files, 106, true, 105));
}

void FileAgentProtocolTests::sourceMessagesAreBounded()
{
  Message files{Type::SourceClipboardFiles};
  files.sourceRevision = 1;
  files.sequence = 15;
  QVERIFY(encode(files).isEmpty());
  files.roots = {QStringLiteral("D:/fixture/a")};
  QVERIFY(!encode(files).isEmpty());
  files.sourceRevision = 0;
  QVERIFY(encode(files).isEmpty());
  files.sourceRevision = 1;
  files.sequence = 0;
  QVERIFY(encode(files).isEmpty());
  files.sequence = 15;
  files.roots = {QString(32769, QChar('x'))};
  QVERIFY(encode(files).isEmpty());
  files.roots = QStringList(deskflow::FileTransferSession::maxEntries + 1, QStringLiteral("x"));
  QVERIFY(encode(files).isEmpty());
  Message changed{Type::SourceChanged};
  changed.sourceRevision = 2;
  changed.sequence = 16;
  Message decoded{Type::Ready};
  const auto frame = encode(changed);
  QVERIFY(!frame.isEmpty());
  QVERIFY(decode(frame.mid(4), decoded));
  QVERIFY(!decode(frame.mid(4) + QByteArray(1, '\0'), decoded));
  Message start{Type::StartSend};
  start.generation = 8;
  start.sourceRevision = 7;
  start.sequence = 17;
  start.roots = {QStringLiteral("D:/fixture/a")};
  QVERIFY(decode(encode(start).mid(4), decoded));
  QCOMPARE(decoded.sourceRevision, quint64(7));
}

void FileAgentProtocolTests::sourcePermissionIsCheckedBeforeLifetimeChanges()
{
  bool allowed = false;
  SourceNotificationLifetime lifetime([&] { return allowed; });
  Message files{Type::SourceClipboardFiles};
  files.sourceRevision = 2;
  files.sequence = 202;
  files.roots = {QStringLiteral("D:/fixture/a")};
  // This gate precedes Bridge's cancelSession and StartSend, so a server with
  // multiple peers cannot cancel an active receive or emit new network data.
  QVERIFY(!lifetime.accept(files, 202, true, 201));
  Message changed{Type::SourceChanged};
  changed.sourceRevision = 3;
  changed.sequence = 203;
  QVERIFY(!lifetime.accept(changed, 203, true, 201));
  allowed = true;
  // Rejection did not even advance the observation lifetime.
  QVERIFY(lifetime.accept(files, 202, true, 201));
}

void FileAgentProtocolTests::imageMessagesRoundTrip_data()
{
  QTest::addColumn<QString>("state");
  QTest::addColumn<QString>("error");
  QTest::newRow("prepare") << QString() << QString();
  QTest::newRow("ready") << QStringLiteral("ready") << QString();
  QTest::newRow("failed") << QStringLiteral("failed") << QStringLiteral("clipboardImageEncodeFailed");
  QTest::newRow("cancelled") << QStringLiteral("cancelled") << QStringLiteral("clipboardChanged");
  QTest::newRow("error-boundary") << QStringLiteral("failed") << QString(128, QChar('e'));
}

void FileAgentProtocolTests::imageMessagesRoundTrip()
{
  QFETCH(QString, state);
  QFETCH(QString, error);
  Message message{state.isEmpty() ? Type::ImagePrepare : Type::ImageResult};
  message.id = QStringLiteral("a020fe81-c41a-4cc1-a275-8536fd835e3e");
  message.sequence = 42;
  message.text = state;
  message.progress.detail = error;
  // Image preparations are independent of file transfer generations.
  message.generation = 123;
  message.sourceRevision = 456;
  const auto frame = encode(message);
  QVERIFY(!frame.isEmpty());
  Decoder decoder;
  std::vector<Message> messages;
  for (const auto byte : frame)
    QVERIFY(decoder.append(QByteArray(1, byte), messages));
  QVERIFY(decoder.complete());
  QCOMPARE(messages.size(), size_t(1));
  const auto &decoded = messages.front();
  QCOMPARE(decoded.type, message.type);
  QCOMPARE(decoded.id, message.id);
  QCOMPARE(decoded.sequence, message.sequence);
  QCOMPARE(decoded.text, state);
  QCOMPARE(decoded.progress.detail, error);
  QCOMPARE(decoded.generation, quint64(0));
  QCOMPARE(decoded.sourceRevision, quint64(0));
  QVERIFY(decoded.roots.isEmpty());
  QVERIFY(decoded.payload.isEmpty());
}

void FileAgentProtocolTests::imageMessagesRejectInvalidFields()
{
  for (const auto type : {Type::ImagePrepare, Type::ImageResult}) {
    Message message{type};
    message.id = QStringLiteral("a020fe81-c41a-4cc1-a275-8536fd835e3e");
    message.sequence = 42;
    message.text = QStringLiteral("ready");
    QVERIFY(!encode(message).isEmpty());
    for (const auto &id :
         {QString(), QStringLiteral("bad-image-id"), QStringLiteral("00000000-0000-0000-0000-000000000000"),
          QStringLiteral("z020fe81-c41a-4cc1-a275-8536fd835e3e")}) {
      auto invalid = message;
      invalid.id = id;
      QVERIFY(encode(invalid).isEmpty());
    }
    message.sequence = 0;
    QVERIFY(encode(message).isEmpty());
  }
  Message result{Type::ImageResult};
  result.id = QStringLiteral("a020fe81-c41a-4cc1-a275-8536fd835e3e");
  result.sequence = 42;
  for (const auto &state :
       {QString(), QStringLiteral("sending"), QStringLiteral("completed"), QStringLiteral("READY")}) {
    result.text = state;
    QVERIFY(encode(result).isEmpty());
  }
  result.text = QStringLiteral("failed");
  result.progress.detail = QString(129, QChar('e'));
  QVERIFY(encode(result).isEmpty());
  result.progress.detail = QString(43, QChar(0x20ac)); // 129 bytes in UTF-8.
  QVERIFY(encode(result).isEmpty());
  result.progress.detail = QString(QChar(0));
  QVERIFY(encode(result).isEmpty());
}

void FileAgentProtocolTests::imageMessagesRejectMalformedPayloads()
{
  for (const auto type : {Type::ImagePrepare, Type::ImageResult}) {
    Message message{type};
    message.id = QStringLiteral("a020fe81-c41a-4cc1-a275-8536fd835e3e");
    message.sequence = 42;
    message.text = QStringLiteral("ready");
    const auto payload = encode(message).mid(4);
    QVERIFY(!payload.isEmpty());
    Message decoded{Type::Ready};
    QVERIFY(decode(payload, decoded));
    for (qsizetype length = 0; length < payload.size(); ++length)
      QVERIFY(!decode(payload.first(length), decoded));
    QVERIFY(!decode(payload + QByteArray(1, '\0'), decoded));
    auto invalid = payload;
    invalid.replace(2, 4, QByteArray(4, '\0')); // Zero native sequence.
    QVERIFY(!decode(invalid, decoded));
    invalid = payload;
    invalid[10] = 'z'; // UUID data follows version, type, sequence and length.
    QVERIFY(!decode(invalid, decoded));
    invalid[10] = char(0xff);
    QVERIFY(!decode(invalid, decoded));
    if (type == Type::ImageResult) {
      invalid = payload;
      invalid.replace(50, 5, "other"); // Same length, unknown state.
      QVERIFY(!decode(invalid, decoded));
      invalid = payload;
      invalid.replace(55, 4, QByteArray::fromHex("00000081"));
      invalid += QByteArray(129, 'e');
      QVERIFY(!decode(invalid, decoded));
    }
  }
}

void FileAgentProtocolTests::pipeEofDisablesTransport()
{
#ifdef Q_OS_WIN
  HANDLE inputRead = nullptr, inputWrite = nullptr, outputRead = nullptr, outputWrite = nullptr;
  QVERIFY(CreatePipe(&inputRead, &inputWrite, nullptr, 4096));
  QVERIFY(CreatePipe(&outputRead, &outputWrite, nullptr, 4096));
  WindowsTransport transport(inputRead, outputWrite, {});
  CloseHandle(inputWrite);
  QTRY_VERIFY_WITH_TIMEOUT(transport.failed(), 1000);
  QVERIFY(!transport.send(Message{Type::Ready}));
  CloseHandle(outputRead);
#else
  QSKIP("Windows pipe transport");
#endif
}

void FileAgentProtocolTests::pipeDataAndAckWakeWithoutPolling()
{
#ifdef Q_OS_WIN
  HANDLE dataRead = nullptr, dataWrite = nullptr, ackRead = nullptr, ackWrite = nullptr;
  QVERIFY(CreatePipe(&dataRead, &dataWrite, nullptr, 64 * 1024));
  QVERIFY(CreatePipe(&ackRead, &ackWrite, nullptr, 64 * 1024));
  const auto dataReady = std::make_shared<QSemaphore>();
  const auto ackReady = std::make_shared<QSemaphore>();
  WindowsTransport agent(ackRead, dataWrite, [ackReady] { ackReady->release(); });
  WindowsTransport core(dataRead, ackWrite, [dataReady] { dataReady->release(); });

  // A full chunk plus its envelope always spans the production pipe capacity.
  // Deliver each ACK before sending the next chunk so polling delays accumulate.
  Message data{Type::Send}, ack{Type::Receive};
  data.generation = ack.generation = 1;
  data.payload = QByteArray("DFF1\x01\x03", 6) + QByteArray(16, 'i') + QByteArray(4, '\0');
  ack.payload = data.payload;
  ack.payload[5] = 6;
  data.payload.append(64 * 1024, 'x');
  QElapsedTimer timer;
  timer.start();
  for (int i = 0; i < 96; ++i) {
    data.payload[25] = ack.payload[25] = char(i);
    QVERIFY(agent.send(data));
    QVERIFY(dataReady->tryAcquire(1, 1000));
    const auto frames = core.take();
    QCOMPARE(frames.size(), size_t(1));
    QCOMPARE(frames.front().payload, data.payload);
    QVERIFY(core.send(ack));
    QVERIFY(ackReady->tryAcquire(1, 1000));
    const auto replies = agent.take();
    QCOMPARE(replies.size(), size_t(1));
    QCOMPARE(replies.front().payload, ack.payload);
  }
  qInfo() << "96 local 64 KiB file agent data/ACK round trips (ms):" << timer.elapsed();

  // Closing an idle endpoint must release its peer even while both objects
  // are still alive. A blocked reader must not hold the write end open.
  agent.stop();
  QTRY_VERIFY_WITH_TIMEOUT(core.failed(), 1000);
#else
  QSKIP("Windows pipe transport");
#endif
}

void FileAgentProtocolTests::stalledPipeHasBoundedQueueAndStop()
{
#ifdef Q_OS_WIN
  HANDLE inputRead = nullptr, inputWrite = nullptr, outputRead = nullptr, outputWrite = nullptr;
  QVERIFY(CreatePipe(&inputRead, &inputWrite, nullptr, 4096));
  QVERIFY(CreatePipe(&outputRead, &outputWrite, nullptr, 4096));
  WindowsTransport transport(inputRead, outputWrite, {});
  Message message{Type::StartSend};
  message.generation = 1;
  for (int i = 0; i < 128; ++i)
    message.roots.push_back(QString(16000, 'x'));
  QVERIFY(transport.send(message));
  QTest::qWait(20); // A 2 MiB write cannot fit the unread 4 KiB pipe.
  bool rejected = false;
  for (int i = 0; i < 12 && !rejected; ++i)
    rejected = !transport.send(message);
  QVERIFY(rejected);
  QVERIFY(transport.failed());
  QElapsedTimer timer;
  timer.start();
  transport.stop();
  QVERIFY(timer.elapsed() < 200);
  CloseHandle(inputWrite);
  CloseHandle(outputRead); // Releases the blocked worker; the event thread never joins it.
#else
  QSKIP("Windows pipe transport");
#endif
}

QTEST_GUILESS_MAIN(FileAgentProtocolTests)
