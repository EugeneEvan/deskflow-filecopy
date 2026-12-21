/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "ServerProxyTests.h"

#include "base/Event.h"
#include "base/IEventQueue.h"
#include "client/Client.h"
#include "client/ServerProxy.h"
#include "client/ServerProxyFileTransfer.h"
#include "common/Settings.h"
#include "deskflow/AppUtil.h"
#include "deskflow/Clipboard.h"
#include "deskflow/FileTransferBridge.h"
#include "deskflow/FileTransferFormat.h"
#include "deskflow/PlatformScreen.h"
#include "deskflow/ProtocolTypes.h"
#include "deskflow/ProtocolUtil.h"
#include "deskflow/Screen.h"
#include "deskflow/ipc/CoreIpcServer.h"
#include "io/IStream.h"
#include "net/IDataSocket.h"
#include "net/ISocketFactory.h"
#include "net/SocketException.h"
#include "server/ClientProxy1_6.h"
#include "server/ClientProxyFileTransfer.h"
#include "server/PrimaryClient.h"
#include "server/Server.h"

#include <QElapsedTimer>
#include <QFile>
#include <QTest>
#include <QtEndian>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

class TestAppUtil : public AppUtil
{
public:
  int run() override
  {
    return 0;
  }

  std::vector<std::string> getKeyboardLayoutList() override
  {
    return {"en"};
  }

  std::string getCurrentLanguageCode() override
  {
    return "en";
  }
};

class FakeStream : public IDataSocket
{
public:
  FakeStream() : IDataSocket(nullptr)
  {
  }
  void bind(const NetworkAddress &) override
  {
    throw SocketBindException(QStringLiteral("test interface unavailable"));
  }
  void connect(const NetworkAddress &) override
  {
    QFAIL("Unexpected connection on a fake socket");
  }
  bool isFatal() const override
  {
    return false;
  }

  void push(const std::string &bytes)
  {
    m_chunks.push_back(bytes);
  }

  void close() override
  {
    m_chunks.clear();
    m_inputShutdown = true;
  }

  uint32_t read(void *buffer, uint32_t size) override
  {
    if (m_inputShutdown || m_chunks.empty() || size == 0) {
      return 0;
    }

    auto &front = m_chunks.front();
    const size_t bytesToRead = std::min(static_cast<size_t>(size), front.size());
    if (buffer != nullptr) {
      std::memcpy(buffer, front.data(), bytesToRead);
    }

    front.erase(0, bytesToRead);
    if (front.empty()) {
      m_chunks.pop_front();
    }
    return static_cast<uint32_t>(bytesToRead);
  }

  void write(const void *data, uint32_t size) override
  {
    m_output.append(static_cast<const char *>(data), size);
  }

  std::string takeOutput()
  {
    return std::exchange(m_output, {});
  }

  void flush() override
  {
  }

  void shutdownInput() override
  {
    close();
  }

  void shutdownOutput() override
  {
  }

  void *getEventTarget() const override
  {
    return const_cast<FakeStream *>(this);
  }

  bool isReady() const override
  {
    return !m_inputShutdown && !m_chunks.empty();
  }

  uint32_t getSize() const override
  {
    size_t total = 0;
    for (const auto &chunk : m_chunks) {
      total += chunk.size();
    }
    return static_cast<uint32_t>(std::min<size_t>(total, UINT32_MAX));
  }

private:
  std::deque<std::string> m_chunks;
  bool m_inputShutdown = false;
  std::string m_output;
};

class BufferedStream : public FakeStream
{
public:
  void write(const void *data, uint32_t size) override
  {
    FakeStream::write(data, size);
    state = OutputState::Pending;
  }

  OutputState outputState() const override
  {
    return state;
  }

  void flush() override
  {
    QFAIL("Clipboard must not block on flush()");
  }

  OutputState state = OutputState::Flushed;
};

class RecordingEventQueue : public IEventQueue
{
public:
  ~RecordingEventQueue() override
  {
    for (const auto &event : m_addedEvents) {
      Event::deleteData(event);
    }
  }

  int loop() override
  {
    return 0;
  }

  void adoptBuffer(IEventQueueBuffer *) override
  {
  }

  bool getEvent(Event &, double = -1.0) override
  {
    return false;
  }

  bool dispatchEvent(const Event &event) override
  {
    const auto handler = m_handlers.find(HandlerKey{event.getType(), event.getTarget()});
    if (handler == m_handlers.end()) {
      return false;
    }

    const auto callback = handler->second;
    callback(event);
    return true;
  }

  void addEvent(Event &&event) override
  {
    std::lock_guard lock(m_addedMutex);
    m_addedEvents.emplace_back(std::move(event));
  }

  void dispatchPosted()
  {
    std::vector<Event> pending;
    {
      std::lock_guard lock(m_addedMutex);
      pending.swap(m_addedEvents);
    }
    for (const auto &event : pending) {
      dispatchEvent(event);
      Event::deleteData(event);
    }
  }

  EventQueueTimer *newTimer(double, void *) override
  {
    m_periodicTimer = makeTimer();
    return m_periodicTimer;
  }

  EventQueueTimer *newOneShotTimer(double, void *) override
  {
    return makeTimer();
  }

  void deleteTimer(EventQueueTimer *timer) override
  {
    if (timer == m_periodicTimer)
      m_periodicTimer = nullptr;
  }

  void addHandler(EventTypes type, void *target, const EventHandler &handler) override
  {
    m_handlers[HandlerKey{type, target}] = handler;
  }

  void removeHandler(EventTypes type, void *target) override
  {
    m_handlers.erase(HandlerKey{type, target});
  }

  void removeHandlers(void *target) override
  {
    for (auto it = m_handlers.begin(); it != m_handlers.end();) {
      if (it->first.target == target) {
        it = m_handlers.erase(it);
      } else {
        ++it;
      }
    }
  }

  void waitForReady() const override
  {
  }

  void *getSystemTarget() override
  {
    return this;
  }

  EventQueueTimer *timer()
  {
    return m_periodicTimer ? m_periodicTimer : m_lastTimer;
  }

  const std::vector<Event> &addedEvents() const
  {
    return m_addedEvents;
  }

private:
  EventQueueTimer *makeTimer()
  {
    m_timerStorage.push_back(0);
    m_lastTimer = reinterpret_cast<EventQueueTimer *>(&m_timerStorage.back());
    return m_lastTimer;
  }
  struct HandlerKey
  {
    EventTypes type;
    void *target;

    bool operator<(const HandlerKey &other) const
    {
      if (type != other.type) {
        return static_cast<uint32_t>(type) < static_cast<uint32_t>(other.type);
      }
      return std::less<void *>{}(target, other.target);
    }
  };

  std::deque<int> m_timerStorage;
  EventQueueTimer *m_lastTimer = nullptr;
  EventQueueTimer *m_periodicTimer = nullptr;
  std::map<HandlerKey, EventHandler> m_handlers;
  std::vector<Event> m_addedEvents;
  std::mutex m_addedMutex;
};

class MemoryScreen : public PlatformScreen
{
public:
  explicit MemoryScreen(IEventQueue *events) : PlatformScreen(events)
  {
  }
  Clipboard clipboard;
  bool rejectWrites = false;
  bool rejectReads = false;
  mutable int reads = 0;
  const Clipboard *subsequentClipboard = nullptr;
  int writes = 0;
  void *getEventTarget() const override
  {
    return const_cast<MemoryScreen *>(this);
  }
  bool getClipboard(ClipboardID, IClipboard *target) const override
  {
    ++reads;
    if (rejectReads)
      return false;
    return Clipboard::copy(target, reads > 1 && subsequentClipboard ? subsequentClipboard : &clipboard);
  }
  bool setClipboard(ClipboardID, const IClipboard *source) override
  {
    if (!source || rejectWrites)
      return false;
    ++writes;
    return Clipboard::copy(&clipboard, source);
  }
  void setText(const std::string &text)
  {
    clipboard.open(0);
    clipboard.empty();
    clipboard.add(IClipboard::Format::Text, text);
    clipboard.close();
  }
  std::string text() const
  {
    clipboard.open(0);
    const auto result = clipboard.get(IClipboard::Format::Text);
    clipboard.close();
    return result;
  }
  void getShape(int32_t &x, int32_t &y, int32_t &width, int32_t &height) const override
  {
    x = y = 0;
    width = height = 100;
  }
  void getCursorPos(int32_t &x, int32_t &y) const override
  {
    x = y = 0;
  }
  void getCursorCenter(int32_t &x, int32_t &y) const override
  {
    x = y = 50;
  }
  void reconfigure(uint32_t) override
  {
  }
  uint32_t activeSides() override
  {
    return 0;
  }
  void warpCursor(int32_t, int32_t) override
  {
  }
  uint32_t registerHotKey(KeyID, KeyModifierMask) override
  {
    return 0;
  }
  void unregisterHotKey(uint32_t) override
  {
  }
  void fakeInputBegin() override
  {
  }
  void fakeInputEnd() override
  {
  }
  int32_t getJumpZoneSize() const override
  {
    return 0;
  }
  bool isAnyMouseButtonDown(uint32_t &) const override
  {
    return false;
  }
  void fakeMouseButton(ButtonID, bool) override
  {
  }
  void fakeMouseMove(int32_t, int32_t) override
  {
  }
  void fakeMouseRelativeMove(int32_t, int32_t) const override
  {
  }
  void fakeMouseWheel(ScrollDelta) const override
  {
  }
  void fakeAllKeysUp() override
  {
    // Clipboard-only fixtures have no key state or held keys.
  }
  void enable() override
  {
  }
  void disable() override
  {
  }
  void enter() override
  {
  }
  bool canLeave() override
  {
    return true;
  }
  void leave() override
  {
  }
  void checkClipboards() override
  {
  }
  void openScreensaver(bool) override
  {
  }
  void closeScreensaver() override
  {
  }
  void screensaver(bool) override
  {
  }
  void resetOptions() override
  {
  }
  void setOptions(const OptionsList &) override
  {
  }
  void setHalfDuplexMask(KeyModifierMask) override
  {
  }
  void setSequenceNumber(uint32_t) override
  {
  }
  bool isPrimary() const override
  {
    return false;
  }
  std::string getSecureInputApp() const override
  {
    return {};
  }

protected:
  void updateButtons() override
  {
  }
  IKeyState *getKeyState() const override
  {
    return nullptr;
  }
  void handleSystemEvent(const Event &) override
  {
  }
};

class UnusedSocketFactory : public ISocketFactory
{
public:
  IDataSocket *create(IArchNetwork::AddressFamily, SecurityLevel) const override
  {
    return nullptr;
  }
  IListenSocket *createListen(IArchNetwork::AddressFamily, SecurityLevel) const override
  {
    return nullptr;
  }
};

class MemoryPrimaryClient : public PrimaryClient
{
public:
  using PrimaryClient::PrimaryClient;
  void enable() override
  {
  }
  void disable() override
  {
  }
  KeyModifierMask getToggleMask() const override
  {
    return 0;
  }
  bool leave() override
  {
    return true;
  }
  void enter(int32_t, int32_t, uint32_t, KeyModifierMask, bool) override
  {
  }
};

class MemoryClientProxy : public ClientProxy1_6
{
public:
  using ClientProxy1_6::ClientProxy1_6;
  void getShape(int32_t &x, int32_t &y, int32_t &width, int32_t &height) const override
  {
    x = y = 0;
    width = height = 100;
  }
  void setLocalClipboard(const IClipboard *source, ClipboardID id = kClipboardClipboard)
  {
    Clipboard::copy(&m_clipboard[id].m_clipboard, source);
  }
};

void setImage(Clipboard &clipboard, const std::string &pixels)
{
  clipboard.open(0);
  clipboard.empty();
  clipboard.add(IClipboard::Format::Bitmap, pixels);
  clipboard.close();
}

size_t queuedClipboardChunks(const RecordingEventQueue &events)
{
  return std::count_if(events.addedEvents().begin(), events.addedEvents().end(), [](const auto &event) {
    return event.getType() == EventTypes::ClipboardSending;
  });
}

bool pumpUntil(RecordingEventQueue &events, const std::function<bool()> &finished)
{
  QElapsedTimer timer;
  timer.start();
  do {
    events.dispatchPosted();
    events.dispatchEvent(Event(EventTypes::Timer, events.timer()));
    if (finished())
      return true;
    QTest::qWait(1);
  } while (timer.elapsed() < 3000);
  return false;
}

bool containsFileFrame(const std::string &output, quint8 type, quint32 sequence)
{
  size_t offset = 0;
  while (output.size() - offset >= 8) {
    if (output.compare(offset, 4, "FCDT") != 0)
      return false;
    const auto size = qFromBigEndian<quint32>(output.data() + offset + 4);
    if (size > output.size() - offset - 8)
      return false;
    const auto *frame = output.data() + offset + 8;
    if (size >= 26 && quint8(frame[5]) == type && qFromBigEndian<quint32>(frame + 22) == sequence)
      return true;
    offset += 8 + size;
  }
  return false;
}

class TestServerProxy : public ServerProxy
{
public:
  using ServerProxy::ServerProxy;

  bool parseHandshakeMessageReturnsDisconnect(const uint8_t *code)
  {
    return parseHandshakeMessage(code) == ConnectionResult::Disconnect;
  }
};

class TestFileServerProxy : public ServerProxyFileTransfer
{
public:
  using ServerProxyFileTransfer::onOptionsChanged;

protected:
  ConnectionResult parseHandshakeMessage(const uint8_t *code) override
  {
    // The initial screen handshake is outside this test's fake Client.
    // Still use the real event-driven frame reader and extension parser.
    return ServerProxyFileTransfer::parseMessage(code);
  }
  using ServerProxyFileTransfer::ServerProxyFileTransfer;
};

Client *undereferenceableClient()
{
  // These paths must queue cleanup without calling through to Client.
  return reinterpret_cast<Client *>(0x1);
}

TestAppUtil &testAppUtil()
{
  static TestAppUtil util;
  return util;
}

const Client::DisconnectRequest *disconnectRequest(const RecordingEventQueue &events)
{
  if (events.addedEvents().size() != 1) {
    return nullptr;
  }
  return static_cast<const Client::DisconnectRequest *>(events.addedEvents().front().getDataObject());
}

} // namespace

void ServerProxyTests::initTestCase()
{
  m_arch.init();
  (void)testAppUtil();
  m_log.setFilter(LogLevel::Level::Debug);
  QVERIFY(m_settingsDirectory.isValid());
  m_originalSettings = Settings::settingsFile();
  Settings::setSettingsFile(m_settingsDirectory.filePath("protocol-client-tests.conf"));
}

void ServerProxyTests::cleanupTestCase()
{
  Settings::setSettingsFile(m_originalSettings);
}

void ServerProxyTests::failedInterfaceBindingReleasesSocket()
{
  struct Factory : UnusedSocketFactory
  {
    struct Socket : FakeStream
    {
      explicit Socket(int &count) : destroyed(count)
      {
      }
      ~Socket() override
      {
        ++destroyed;
      }
      int &destroyed;
    };
    IDataSocket *create(IArchNetwork::AddressFamily, SecurityLevel) const override
    {
      ++created;
      return new Socket(destroyed);
    }
    mutable int created = 0;
    mutable int destroyed = 0;
  };
  RecordingEventQueue events;
  deskflow::Screen screen(new MemoryScreen(&events), &events);
  auto *factory = new Factory;
  Client client(&events, "test-client", NetworkAddress("127.0.0.1", 24800), factory, &screen);
  const auto original = Settings::value(Settings::Core::Interface);
  Settings::setValue(Settings::Core::Interface, QStringLiteral("127.0.0.1"));
  for (int i = 0; i < 3; ++i)
    client.connect();
  Settings::setValue(Settings::Core::Interface, original);
  QCOMPARE(factory->created, 3);
  QCOMPARE(factory->destroyed, factory->created);
}

void ServerProxyTests::handleKeepAliveAlarm_timeout_queuesDisconnectRequest()
{
  RecordingEventQueue events;
  FakeStream stream;
  ServerProxy proxy(undereferenceableClient(), &stream, &events);

  QVERIFY(events.dispatchEvent(Event(EventTypes::Timer, events.timer())));

  QCOMPARE(events.addedEvents().size(), static_cast<size_t>(1));
  const auto &event = events.addedEvents().front();
  QVERIFY(event.getType() == EventTypes::ClientDisconnectRequested);
  QCOMPARE(event.getTarget(), stream.getEventTarget());

  const auto *request = disconnectRequest(events);
  QVERIFY(request != nullptr);
  QVERIFY(request->kind() == Client::DisconnectRequest::Kind::Disconnect);
  QCOMPARE(QString::fromUtf8(request->message()), QStringLiteral("server is not responding"));
}

void ServerProxyTests::handleData_incompleteMessage_queuesDisconnectRequest()
{
  RecordingEventQueue events;
  FakeStream stream;
  stream.push("DF");
  ServerProxy proxy(undereferenceableClient(), &stream, &events);

  QVERIFY(events.dispatchEvent(Event(EventTypes::StreamInputReady, stream.getEventTarget())));

  QCOMPARE(events.addedEvents().size(), static_cast<size_t>(1));
  const auto &event = events.addedEvents().front();
  QVERIFY(event.getType() == EventTypes::ClientDisconnectRequested);
  QCOMPARE(event.getTarget(), stream.getEventTarget());

  const auto *request = disconnectRequest(events);
  QVERIFY(request != nullptr);
  QVERIFY(request->kind() == Client::DisconnectRequest::Kind::Disconnect);
  QCOMPARE(QString::fromUtf8(request->message()), QStringLiteral("incomplete message from server"));
}

void ServerProxyTests::parseHandshakeMessage_protocolError_queuesRefusalRequest()
{
  RecordingEventQueue events;
  FakeStream stream;
  TestServerProxy proxy(undereferenceableClient(), &stream, &events);

  QVERIFY(proxy.parseHandshakeMessageReturnsDisconnect(reinterpret_cast<const uint8_t *>(kMsgEBad)));
  QCOMPARE(events.addedEvents().size(), static_cast<size_t>(1));
  const auto *request = disconnectRequest(events);
  QVERIFY(request != nullptr);
  QVERIFY(request->kind() == Client::DisconnectRequest::Kind::Refuse);
  QVERIFY(request->refusalReason() == deskflow::core::ConnectionRefusal::ProtocolError);
  QCOMPARE(QString::fromUtf8(request->message()), QStringLiteral("server reported a protocol error"));
}

void ServerProxyTests::fileCopyOptionsRequireMatchingCapability()
{
#ifndef Q_OS_WIN
  QSKIP("File copying is currently Windows only");
#endif
  Settings::setValue(Settings::Core::FileTransferEnabled, true);
  Settings::setValue(Settings::Security::TlsEnabled, true);
  Settings::setValue(Settings::Server::EnableClipboard, true);
  RecordingEventQueue events;
  FakeStream stream;
  TestFileServerProxy proxy(undereferenceableClient(), &stream, &events);
  // Exercise the production capability handler used after DSOP decoding.
  // Stock 1.8 options and unknown extension versions must remain silent.
  proxy.onOptionsChanged({kOptionClipboardSharing, 1});
  QVERIFY(stream.takeOutput().empty());
  proxy.onOptionsChanged({kOptionFileCopy, 1});
  QVERIFY(stream.takeOutput().empty());
  proxy.onOptionsChanged({kOptionFileCopy, kFileCopyCapability});
  QCOMPARE(stream.takeOutput(), std::string("FCHL"));
  QVERIFY(!proxy.canTransferFiles()); // FCHA has not arrived yet.
  proxy.onOptionsChanged({kOptionFileCopy, kFileCopyCapability});
  QVERIFY(stream.takeOutput().empty());
}

void ServerProxyTests::fileCopyDisabledDoesNotSendHello()
{
  Settings::setValue(Settings::Core::FileTransferEnabled, false);
  RecordingEventQueue events;
  FakeStream stream;
  TestFileServerProxy proxy(undereferenceableClient(), &stream, &events);
  proxy.onOptionsChanged({kOptionFileCopy, kFileCopyCapability});
  QVERIFY(stream.takeOutput().empty());
  QVERIFY(!proxy.canTransferFiles());
}

void ServerProxyTests::fileCopyAcknowledgmentUsesMessageParser()
{
#ifndef Q_OS_WIN
  QSKIP("File copying is currently Windows only");
#endif
  Settings::setValue(Settings::Core::FileTransferEnabled, true);
  Settings::setValue(Settings::Security::TlsEnabled, true);
  Settings::setValue(Settings::Server::EnableClipboard, true);
  RecordingEventQueue events;
  FakeStream stream;
  TestFileServerProxy proxy(undereferenceableClient(), &stream, &events);
  proxy.onOptionsChanged({kOptionFileCopy, kFileCopyCapability});
  QCOMPARE(stream.takeOutput(), std::string("FCHL"));
  QVERIFY(!proxy.canTransferFiles());
  stream.push("FCHA");
  QVERIFY(events.dispatchEvent(Event(EventTypes::StreamInputReady, stream.getEventTarget())));
  QVERIFY(proxy.canTransferFiles());
  QVERIFY(events.addedEvents().empty());
  stream.push("FCHA");
  QVERIFY(events.dispatchEvent(Event(EventTypes::StreamInputReady, stream.getEventTarget())));
  QCOMPARE(events.addedEvents().size(), size_t(1));
  QCOMPARE(events.addedEvents().front().getType(), EventTypes::ClientDisconnectRequested);
}

void ServerProxyTests::withdrawnFileCopyIgnoresLateFrames()
{
#ifndef Q_OS_WIN
  QSKIP("File copying is currently Windows only");
#endif
  Settings::setValue(Settings::Core::FileTransferEnabled, true);
  Settings::setValue(Settings::Security::TlsEnabled, true);
  Settings::setValue(Settings::Server::EnableClipboard, true);
  RecordingEventQueue events;
  FakeStream stream;
  TestFileServerProxy proxy(undereferenceableClient(), &stream, &events);
  proxy.onOptionsChanged({kOptionFileCopy, kFileCopyCapability});
  stream.takeOutput();
  stream.push("FCHA");
  events.dispatchEvent(Event(EventTypes::StreamInputReady, stream.getEventTarget()));
  QVERIFY(proxy.canTransferFiles());
  proxy.onOptionsChanged({});
  QVERIFY(!proxy.canTransferFiles());
  stream.push(std::string("FCDT\0\0\0\1x", 9));
  events.dispatchEvent(Event(EventTypes::StreamInputReady, stream.getEventTarget()));
  QVERIFY(events.addedEvents().empty());
  proxy.onOptionsChanged({kOptionFileCopy, kFileCopyCapability});
  QCOMPARE(stream.takeOutput(), std::string("FCHL"));
  stream.push("FCHA");
  events.dispatchEvent(Event(EventTypes::StreamInputReady, stream.getEventTarget()));
  QVERIFY(proxy.canTransferFiles());
}

void ServerProxyTests::unavailableFileAgentIgnoresPendingAcknowledgment()
{
#ifndef Q_OS_WIN
  QSKIP("File copying is currently Windows only");
#endif
  Settings::setValue(Settings::Core::FileTransferEnabled, true);
  Settings::setValue(Settings::Security::TlsEnabled, true);
  Settings::setValue(Settings::Server::EnableClipboard, true);
  RecordingEventQueue events;
  FakeStream stream;
  TestFileServerProxy proxy(undereferenceableClient(), &stream, &events);
  proxy.onOptionsChanged({kOptionFileCopy, kFileCopyCapability});
  QCOMPARE(stream.takeOutput(), std::string("FCHL"));
  Settings::setValue(Settings::Core::FileTransferEnabled, false);
  stream.push("FCHA");
  events.dispatchEvent(Event(EventTypes::StreamInputReady, stream.getEventTarget()));
  const bool disconnected = !events.addedEvents().empty();
  Settings::setValue(Settings::Core::FileTransferEnabled, true);
  QVERIFY(!disconnected);
  QVERIFY(!proxy.canTransferFiles());
}

void ServerProxyTests::receivedFilesReplaceOwnedClipboard_data()
{
  QTest::addColumn<QString>("interruption");
  QTest::newRow("owned-old-clipboard") << QString();
  QTest::newRow("user-cancelled") << QStringLiteral("cancel");
  QTest::newRow("new-local-copy") << QStringLiteral("copy");
  QTest::newRow("sharing-disabled") << QStringLiteral("disabled");
  QTest::newRow("clipboard-size-zero") << QStringLiteral("zero");
  QTest::newRow("native-publication-failed") << QStringLiteral("write-failed");
}

void ServerProxyTests::receivedFilesReplaceOwnedClipboard()
{
#ifndef Q_OS_WIN
  QSKIP("File copying is currently Windows only");
#endif
  QFETCH(QString, interruption);
  QTemporaryDir source;
  QTemporaryDir cache;
  QVERIFY(source.isValid() && cache.isValid());
  const QByteArray contents("verified incoming file");
  QFile original(source.filePath("received.txt"));
  QVERIFY(original.open(QIODevice::WriteOnly));
  QCOMPARE(original.write(contents), contents.size());
  original.close();
  Settings::setValue(Settings::Core::FileTransferEnabled, true);
  Settings::setValue(Settings::Security::TlsEnabled, true);
  Settings::setValue(Settings::Server::EnableClipboard, true);
  Settings::setValue(Settings::Core::FileTransferCachePath, cache.path());

  // A real sender creates the complete, checksummed FCDT batch. Clipboard
  // contents stay in MemoryScreen; Bridge only reads the OS sequence number.
  QList<QByteArray> frames;
  deskflow::FileTransferSession sender({[&](const QByteArray &frame) { frames.append(frame); }}, source.path());
  sender.startSend({original.fileName()});
  QTRY_VERIFY_WITH_TIMEOUT(
      ([&] {
        sender.pump();
        return frames.size() == 5;
      })(),
      3000
  );

  RecordingEventQueue events;
  FakeStream stream;
  auto *memory = new MemoryScreen(&events);
  deskflow::Screen screen(memory, &events);
  Client client(&events, "test-client", NetworkAddress(), new UnusedSocketFactory, &screen);
  auto *proxy = new TestFileServerProxy(&client, &stream, &events);
  client.m_server = proxy;
  client.m_active = true;
  std::fill(std::begin(client.m_ownClipboard), std::end(client.m_ownClipboard), false);
  std::fill(std::begin(client.m_sentClipboard), std::end(client.m_sentClipboard), false);
  proxy->onOptionsChanged({kOptionFileCopy, kFileCopyCapability});
  QCOMPARE(stream.takeOutput(), std::string("FCHL"));
  stream.push("FCHA");
  QVERIFY(events.dispatchEvent(Event(EventTypes::StreamInputReady, stream.getEventTarget())));
  QVERIFY(proxy->canTransferFiles());

  memory->setText("old local clipboard");
  IScreen::ClipboardInfo grabbed{kClipboardClipboard, 0};
  const Event localCopy(
      EventTypes::ClipboardGrabbed, client.getEventTarget(), &grabbed, Event::EventFlags::DontFreeData
  );
  client.handleClipboardGrabbed(localCopy);
  QVERIFY(client.m_ownClipboard[kClipboardClipboard]);
  stream.takeOutput(); // Discard the outbound notification for the old local copy.

  const auto receive = [&](const QByteArray &frame) {
    FakeStream encoded;
    const std::string payload(frame.constData(), frame.size());
    ProtocolUtil::writef(&encoded, "FCDT%s", &payload);
    stream.push(encoded.takeOutput());
    return events.dispatchEvent(Event(EventTypes::StreamInputReady, stream.getEventTarget()));
  };
  std::string replies;
  QVERIFY(receive(frames.front()));
  QVERIFY(pumpUntil(events, [&] {
    replies += stream.takeOutput();
    return containsFileFrame(replies, 6, 0);
  }));
  for (qsizetype i = 1; i < frames.size(); ++i)
    QVERIFY(receive(frames[i]));

  const bool cancelled = interruption == "cancel" || interruption == "copy";
  if (interruption == "cancel") {
    deskflow::FileTransferBridge::requestCancelAll();
    events.dispatchEvent(Event(EventTypes::Timer, events.timer()));
  } else if (interruption == "copy") {
    memory->setText("new local clipboard");
    client.handleClipboardGrabbed(localCopy);
    stream.takeOutput(); // This local CCLP is unrelated to the inbound FCDT batch.
  } else if (interruption == "disabled") {
    client.setOptions({kOptionClipboardSharing, 0});
  } else if (interruption == "zero") {
    client.setOptions({kOptionClipboardSharingSize, 0});
  } else if (interruption == "write-failed") {
    memory->rejectWrites = true;
  }
  replies.clear();
  QVERIFY(pumpUntil(events, [&] {
    replies += stream.takeOutput();
    return containsFileFrame(replies, cancelled ? 7 : 6, cancelled ? 0 : 4);
  }));

  if (!interruption.isEmpty()) {
    QCOMPARE(memory->writes, 0);
    QCOMPARE(
        memory->text(), interruption == "copy" ? std::string("new local clipboard") : std::string("old local clipboard")
    );
    QVERIFY(client.m_ownClipboard[kClipboardClipboard]);
    return;
  }
  QCOMPARE(memory->writes, 1);
  memory->clipboard.open(0);
  const auto roots = FileTransferFormat::unmarshall(memory->clipboard.get(IClipboard::Format::Files));
  memory->clipboard.close();
  QCOMPARE(roots.size(), size_t(1));
  QFile received(QString::fromStdString(roots.front().path));
  QVERIFY(received.open(QIODevice::ReadOnly));
  QCOMPARE(received.readAll(), contents);
  for (ClipboardID id = 0; id < kClipboardEnd; ++id) {
    QVERIFY(!client.m_ownClipboard[id]);
    QCOMPARE(client.m_dataClipboard[id], memory->clipboard.marshall());
  }
}

void ServerProxyTests::alreadyPublishedFilesReplaceOwnedClipboard()
{
  RecordingEventQueue events;
  auto *memory = new MemoryScreen(&events);
  deskflow::Screen screen(memory, &events);
  Client client(&events, "test-client", NetworkAddress(), new UnusedSocketFactory, &screen);
  // The agent has already published and Bridge accepted its generation and
  // native sequence. Legacy ownership can still describe the previous copy.
  client.m_ownClipboard[kClipboardClipboard] = true;
  const QStringList roots{m_settingsDirectory.filePath("agent-received.txt")};
  deskflow::FileTransferBridge::cacheFiles(&memory->clipboard, roots);
  QVERIFY(client.publishTransferredFiles(roots, true));
  QCOMPARE(memory->writes, 0);
  for (ClipboardID id = 0; id < kClipboardEnd; ++id) {
    QVERIFY(!client.m_ownClipboard[id]);
    QCOMPARE(client.m_dataClipboard[id], memory->clipboard.marshall());
  }
}

void ServerProxyTests::activeClientPrefetchesImages_data()
{
  QTest::addColumn<QString>("kind");
  QTest::newRow("image-without-file-agent") << QString("image");
  QTest::newRow("text-still-waits-for-leave") << QString("text");
  QTest::newRow("selection-still-waits-for-leave") << QString("selection");
  QTest::newRow("sharing-disabled") << QString("disabled");
  QTest::newRow("image-exceeds-size-limit") << QString("oversized");
  QTest::newRow("read-failed") << QString("failed");
}

void ServerProxyTests::activeClientPrefetchesImages()
{
  QFETCH(QString, kind);
  Settings::setValue(Settings::Core::FileTransferEnabled, false);
  RecordingEventQueue events;
  FakeStream stream;
  auto *memory = new MemoryScreen(&events);
  deskflow::Screen screen(memory, &events);
  Client client(&events, "test-client", NetworkAddress(), new UnusedSocketFactory, &screen);
  client.m_server = new TestServerProxy(&client, &stream, &events);
  client.m_active = true;
  std::fill(std::begin(client.m_ownClipboard), std::end(client.m_ownClipboard), false);
  std::fill(std::begin(client.m_sentClipboard), std::end(client.m_sentClipboard), false);
  setImage(memory->clipboard, kind == "oversized" ? std::string(2048, 'p') : "first-image");
  if (kind == "text")
    memory->setText("normal text");
  if (kind == "disabled")
    client.setOptions({kOptionClipboardSharing, 0});
  if (kind == "oversized")
    client.setOptions({kOptionClipboardSharingSize, 1});
  IScreen::ClipboardInfo grabbed{kind == "selection" ? kClipboardSelection : kClipboardClipboard, 0};
  const Event copied(EventTypes::ClipboardGrabbed, client.getEventTarget(), &grabbed, Event::EventFlags::DontFreeData);
  Clipboard changedDuringRead;
  setImage(changedDuringRead, "unexpected second snapshot");
  memory->subsequentClipboard = &changedDuringRead;
  memory->rejectReads = kind == "failed";
  client.handleClipboardGrabbed(copied);
  QCOMPARE(memory->reads, kind == "selection" || kind == "disabled" ? 0 : 1);
  memory->subsequentClipboard = nullptr;
  QCOMPARE(queuedClipboardChunks(events), kind == "image" ? size_t(3) : size_t(0));
  if (kind == "text") {
    memory->setText("latest text before leave");
    screen.enter(0);
    QVERIFY(client.leave());
    QCOMPARE(memory->reads, 2);
    events.dispatchPosted();
    const auto output = stream.takeOutput();
    QVERIFY(output.find("latest text before leave") != std::string::npos);
    QVERIFY(output.find("normal text") == std::string::npos);
  }
  if (kind != "image")
    return;
  QVERIFY(client.m_active); // No screen-leave event was needed to send.
  events.dispatchPosted();
  QVERIFY(stream.takeOutput().find("first-image") != std::string::npos);
  setImage(memory->clipboard, "second-image");
  memory->reads = 0;
  client.handleClipboardGrabbed(copied);
  QCOMPARE(memory->reads, 1);
  QCOMPARE(queuedClipboardChunks(events), size_t(3));
  events.dispatchPosted();
  QVERIFY(stream.takeOutput().find("second-image") != std::string::npos);
}

void ServerProxyTests::serverPrefetchesImages_data()
{
  QTest::addColumn<bool>("reverse");
  QTest::addColumn<bool>("image");
  QTest::newRow("primary-image-without-crossing") << false << true;
  QTest::newRow("primary-text-keeps-old-timing") << false << false;
  QTest::newRow("active-client-image-reaches-primary") << true << true;
  QTest::newRow("active-client-text-keeps-old-timing") << true << false;
}

void ServerProxyTests::serverPrefetchesImages()
{
  QFETCH(bool, reverse);
  QFETCH(bool, image);
  Settings::setValue(Settings::Core::FileTransferEnabled, false);
  RecordingEventQueue events;
  deskflow::core::ipc::CoreIpcServer ipc(nullptr); // No listen: never touches the live core pipe.
  auto *memory = new MemoryScreen(&events);
  deskflow::Screen screen(memory, &events);
  MemoryPrimaryClient primary("primary", &screen);
  deskflow::server::Config config(&events);
  QVERIFY(config.addScreen("primary"));
  QVERIFY(config.addScreen("secondary"));
  config.addOption("", kOptionDisableLockToScreen, 1);
  Server server(config, &primary, &screen, &events);
  auto *stream = new FakeStream;
  auto *peer = new MemoryClientProxy("secondary", stream, &server, &events);
  server.adoptClient(peer);
  events.dispatchPosted();
  stream->takeOutput();
  if (reverse) {
    Server::SwitchToScreenInfo target("secondary");
    QVERIFY(events.dispatchEvent(
        Event(EventTypes::ServerSwitchToScreen, config.getInputFilter(), &target, Event::EventFlags::DontFreeData)
    ));
    events.dispatchPosted();
    stream->takeOutput();
  }
  for (const auto &pixels : {std::string("first-image"), std::string("second-image")}) {
    Clipboard content;
    content.open(0);
    content.add(image ? IClipboard::Format::Bitmap : IClipboard::Format::Text, pixels);
    content.close();
    if (reverse)
      peer->setLocalClipboard(&content);
    else
      Clipboard::copy(&memory->clipboard, &content);
    Clipboard changedDuringRead;
    setImage(changedDuringRead, "unexpected second snapshot");
    memory->subsequentClipboard = &changedDuringRead;
    memory->reads = 0;
    IScreen::ClipboardInfo grabbed{kClipboardClipboard, 100};
    auto *source = reverse ? peer->getEventTarget() : primary.getEventTarget();
    QVERIFY(events.dispatchEvent(Event(EventTypes::ClipboardGrabbed, source, &grabbed, Event::EventFlags::DontFreeData))
    );
    if (!reverse)
      QCOMPARE(memory->reads, 1);
    memory->subsequentClipboard = nullptr;
    if (reverse) {
      // Windows reports both IDs, but image ID 0 is available before the
      // legacy Selection payload, which still waits for screen leave.
      IScreen::ClipboardInfo selection{kClipboardSelection, 100};
      QVERIFY(
          events.dispatchEvent(Event(EventTypes::ClipboardGrabbed, source, &selection, Event::EventFlags::DontFreeData))
      );
    }
    if (reverse)
      QVERIFY(
          events.dispatchEvent(Event(EventTypes::ClipboardChanged, source, &grabbed, Event::EventFlags::DontFreeData))
      );
    events.dispatchPosted();
    if (reverse) {
      QCOMPARE(memory->writes, image ? (pixels == "first-image" ? 1 : 2) : 0);
      if (image) {
        memory->clipboard.open(0);
        QCOMPARE(memory->clipboard.get(IClipboard::Format::Bitmap), pixels);
        memory->clipboard.close();
      }
      QVERIFY(stream->takeOutput().find("DCLP") == std::string::npos); // Never echo to the image owner.
    } else {
      QCOMPARE(stream->takeOutput().find(pixels) != std::string::npos, image);
      QCOMPARE(memory->writes, 0); // Never overwrite the source clipboard.
    }
  }
  if (!reverse && !image) {
    memory->setText("latest text before crossing");
    const auto readsBefore = memory->reads;
    Server::SwitchToScreenInfo target("secondary");
    QVERIFY(events.dispatchEvent(
        Event(EventTypes::ServerSwitchToScreen, config.getInputFilter(), &target, Event::EventFlags::DontFreeData)
    ));
    QVERIFY(memory->reads > readsBefore);
    events.dispatchPosted();
    const auto output = stream->takeOutput();
    QVERIFY(output.find("latest text before crossing") != std::string::npos);
    QVERIFY(output.find("second-image") == std::string::npos);
  }
#ifdef Q_OS_WIN
  if (reverse && image) {
    Server::SwitchToScreenInfo target("primary");
    QVERIFY(events.dispatchEvent(
        Event(EventTypes::ServerSwitchToScreen, config.getInputFilter(), &target, Event::EventFlags::DontFreeData)
    ));
    memory->clipboard.open(0);
    QCOMPARE(memory->clipboard.get(IClipboard::Format::Bitmap), std::string("second-image"));
    memory->clipboard.close();
    // A real empty Selection update is different from an unknown cache:
    // after it arrives, later screen replay must retain normal clearing.
    Clipboard empty;
    peer->setLocalClipboard(&empty, kClipboardSelection);
    IScreen::ClipboardInfo selection{kClipboardSelection, 100};
    QVERIFY(events.dispatchEvent(
        Event(EventTypes::ClipboardChanged, peer->getEventTarget(), &selection, Event::EventFlags::DontFreeData)
    ));
    for (const auto *name : {"secondary", "primary"}) {
      Server::SwitchToScreenInfo switchTo(name);
      QVERIFY(events.dispatchEvent(
          Event(EventTypes::ServerSwitchToScreen, config.getInputFilter(), &switchTo, Event::EventFlags::DontFreeData)
      ));
    }
    memory->clipboard.open(0);
    QVERIFY(!memory->clipboard.has(IClipboard::Format::Bitmap));
    memory->clipboard.close();
  }
#endif
}

void ServerProxyTests::clipboardUpdateFromPreviousOwnerIsIgnored()
{
  Settings::setValue(Settings::Core::FileTransferEnabled, false);
  RecordingEventQueue events;
  deskflow::core::ipc::CoreIpcServer ipc(nullptr);
  auto *memory = new MemoryScreen(&events);
  deskflow::Screen screen(memory, &events);
  MemoryPrimaryClient primary("primary", &screen);
  deskflow::server::Config config(&events);
  QVERIFY(config.addScreen("primary"));
  QVERIFY(config.addScreen("secondary"));
  Server server(config, &primary, &screen, &events);
  auto *stream = new FakeStream;
  auto *peer = new MemoryClientProxy("secondary", stream, &server, &events);
  server.adoptClient(peer);
  events.dispatchPosted();
  stream->takeOutput();
  Clipboard oldImage;
  setImage(oldImage, "stale image");
  peer->setLocalClipboard(&oldImage);
  IScreen::ClipboardInfo clipboard{kClipboardClipboard, 0};
  QVERIFY(events.dispatchEvent(
      Event(EventTypes::ClipboardGrabbed, peer->getEventTarget(), &clipboard, Event::EventFlags::DontFreeData)
  ));
  memory->setText("new local copy");
  QVERIFY(events.dispatchEvent(
      Event(EventTypes::ClipboardGrabbed, primary.getEventTarget(), &clipboard, Event::EventFlags::DontFreeData)
  ));
  QVERIFY(events.dispatchEvent(
      Event(EventTypes::ClipboardChanged, peer->getEventTarget(), &clipboard, Event::EventFlags::DontFreeData)
  ));
  QCOMPARE(memory->writes, 0);
  QCOMPARE(memory->text(), std::string("new local copy"));
}

void ServerProxyTests::filePrefetchReadsClipboardOnce_data()
{
  QTest::addColumn<bool>("serverSide");
  QTest::newRow("client-file-prefetch") << false;
  QTest::newRow("primary-file-prefetch") << true;
}

void ServerProxyTests::filePrefetchReadsClipboardOnce()
{
#ifndef Q_OS_WIN
  QSKIP("File copying is currently Windows only");
#endif
  QFETCH(bool, serverSide);
  QTemporaryDir source;
  QTemporaryDir cache;
  QVERIFY(source.isValid() && cache.isValid());
  QFile file(source.filePath("snapshot.txt"));
  QVERIFY(file.open(QIODevice::WriteOnly));
  QCOMPARE(file.write("file snapshot"), qint64(13));
  file.close();
  Settings::setValue(Settings::Core::FileTransferEnabled, true);
  Settings::setValue(Settings::Security::TlsEnabled, true);
  Settings::setValue(Settings::Server::EnableClipboard, true);
  Settings::setValue(Settings::Core::FileTransferCachePath, cache.path());
  RecordingEventQueue events;
  deskflow::core::ipc::CoreIpcServer ipc(nullptr); // No live core pipe.
  auto *memory = new MemoryScreen(&events);
  deskflow::Screen screen(memory, &events);
  deskflow::FileTransferBridge::cacheFiles(&memory->clipboard, {file.fileName()});
  Clipboard laterCopy;
  memory->subsequentClipboard = &laterCopy;
  IScreen::ClipboardInfo grabbed{kClipboardClipboard, 0};
  if (!serverSide) {
    FakeStream stream;
    Client client(&events, "test-client", NetworkAddress(), new UnusedSocketFactory, &screen);
    auto *proxy = new TestFileServerProxy(&client, &stream, &events);
    client.m_server = proxy;
    client.m_active = true;
    std::fill(std::begin(client.m_ownClipboard), std::end(client.m_ownClipboard), false);
    std::fill(std::begin(client.m_sentClipboard), std::end(client.m_sentClipboard), false);
    proxy->onOptionsChanged({kOptionFileCopy, kFileCopyCapability});
    QCOMPARE(stream.takeOutput(), std::string("FCHL"));
    stream.push("FCHA");
    QVERIFY(events.dispatchEvent(Event(EventTypes::StreamInputReady, stream.getEventTarget())));
    QVERIFY(proxy->canTransferFiles());
    client.handleClipboardGrabbed(
        Event(EventTypes::ClipboardGrabbed, client.getEventTarget(), &grabbed, Event::EventFlags::DontFreeData)
    );
    QCOMPARE(memory->reads, 1);
    std::string output;
    QVERIFY(pumpUntil(events, [&] {
      output += stream.takeOutput();
      return output.find("FCDT") != std::string::npos;
    }));
    QVERIFY(client.m_active);
  } else {
    MemoryPrimaryClient primary("primary", &screen);
    deskflow::server::Config config(&events);
    QVERIFY(config.addScreen("primary"));
    QVERIFY(config.addScreen("secondary"));
    Server server(config, &primary, &screen, &events);
    auto *stream = new FakeStream;
    auto *peer = new ClientProxyFileTransfer("secondary", stream, &server, &events);
    // Complete the real DINF handshake before negotiating the extension.
    stream->push("DINF" + QByteArray::fromHex("0000 0000 0064 0064 0000 0000 0000").toStdString());
    QVERIFY(events.dispatchEvent(Event(EventTypes::StreamInputReady, stream->getEventTarget())));
    server.adoptClient(peer);
    events.dispatchPosted();
    stream->takeOutput();
    stream->push("FCHL");
    QVERIFY(events.dispatchEvent(Event(EventTypes::StreamInputReady, stream->getEventTarget())));
    QVERIFY(peer->canTransferFiles());
    stream->takeOutput();
    QVERIFY(events.dispatchEvent(
        Event(EventTypes::ClipboardGrabbed, primary.getEventTarget(), &grabbed, Event::EventFlags::DontFreeData)
    ));
    QCOMPARE(memory->reads, 1);
    std::string output;
    QVERIFY(pumpUntil(events, [&] {
      output += stream->takeOutput();
      return output.find("FCDT") != std::string::npos;
    }));
  }
}

void ServerProxyTests::newCopyDiscardsQueuedImages_data()
{
  QTest::addColumn<bool>("serverSide");
  QTest::addColumn<bool>("replacementImage");
  QTest::newRow("client-image-then-image") << false << true;
  QTest::newRow("client-image-then-text") << false << false;
  QTest::newRow("server-image-then-image") << true << true;
  QTest::newRow("server-image-then-text") << true << false;
}

void ServerProxyTests::newCopyDiscardsQueuedImages()
{
  QFETCH(bool, serverSide);
  QFETCH(bool, replacementImage);
  Settings::setValue(Settings::Core::FileTransferEnabled, false);
  RecordingEventQueue events;
  Clipboard previous;
  Clipboard latest;
  setImage(previous, "old-image-must-not-send");
  setImage(latest, "second-image");
  std::string output;
  if (!serverSide) {
    FakeStream stream;
    TestServerProxy proxy(undereferenceableClient(), &stream, &events);
    proxy.onGrabClipboard(kClipboardClipboard);
    proxy.onClipboardChanged(kClipboardClipboard, &previous);
    // A new text copy sends only CCLP while this client remains active.
    proxy.onGrabClipboard(kClipboardClipboard);
    if (replacementImage)
      proxy.onClipboardChanged(kClipboardClipboard, &latest);
    events.dispatchPosted();
    output = stream.takeOutput();
  } else {
    auto *stream = new FakeStream;
    // Sending clipboard/ownership messages never calls through to Server.
    ClientProxy1_6 proxy("secondary", stream, reinterpret_cast<Server *>(0x1), &events);
    proxy.setClipboardDirty(kClipboardClipboard, true);
    proxy.setClipboard(kClipboardClipboard, &previous);
    proxy.grabClipboard(kClipboardClipboard);
    if (replacementImage)
      proxy.setClipboard(kClipboardClipboard, &latest);
    events.dispatchPosted();
    output = stream->takeOutput();
  }
  QVERIFY(output.find("old-image-must-not-send") == std::string::npos);
  QCOMPARE(output.find("second-image") != std::string::npos, replacementImage);
  if (!replacementImage)
    QVERIFY(output.find("DCLP") == std::string::npos);
}
void ServerProxyTests::largeClipboardYieldsToControlTraffic_data()
{
  QTest::addColumn<bool>("serverSide");
  QTest::newRow("client-to-server") << false;
  QTest::newRow("server-to-client") << true;
}

void ServerProxyTests::largeClipboardYieldsToControlTraffic()
{
  QFETCH(bool, serverSide);
  RecordingEventQueue events;
  BufferedStream local;
  auto *stream = serverSide ? new BufferedStream : &local;
  std::unique_ptr<ClientProxy1_6> server;
  std::unique_ptr<TestServerProxy> client;
  if (serverSide)
    server = std::make_unique<ClientProxy1_6>("peer", stream, reinterpret_cast<Server *>(0x1), &events);
  else
    client = std::make_unique<TestServerProxy>(undereferenceableClient(), stream, &events);
  stream->takeOutput();
  stream->state = deskflow::IStream::OutputState::Flushed;
  Clipboard image;
  constexpr size_t chunk = 512 * 1024;
  setImage(image, std::string(5 * chunk + 17, 'x'));
  const auto payload = image.marshall(false);
  Clipboard selection;
  setImage(selection, "second-clipboard");
  auto send = [&](ClipboardID id, const Clipboard &source) {
    if (serverSide) {
      server->setClipboardDirty(id, true);
      server->setClipboard(id, &source);
    } else {
      client->onClipboardChanged(id, &source);
    }
  };
  send(kClipboardClipboard, image);
  send(kClipboardSelection, selection);
  // The receiver has one assembly state for both IDs. A second DataStart
  // cannot overtake this image. At most one payload is posted per batch.
  QVERIFY(queuedClipboardChunks(events) <= 3);
  std::string wire;
  for (int pass = 0; pass < 7; ++pass) {
    QVERIFY(queuedClipboardChunks(events) > 0);
    QVERIFY(queuedClipboardChunks(events) <= 3);
    events.dispatchPosted();
    const auto batch = stream->takeOutput();
    QVERIFY(!batch.empty());
    QVERIFY(batch.size() <= chunk + 64);
    wire += batch;
    // A stale flush while bytes remain buffered must not queue another batch.
    const Event drained(EventTypes::StreamOutputFlushed, stream->getEventTarget());
    QVERIFY(events.dispatchEvent(drained));
    QCOMPARE(queuedClipboardChunks(events), size_t(0));
    if (pass == 0) {
      ProtocolUtil::writef(stream, kMsgCKeepAlive);
      QCOMPARE(stream->takeOutput(), std::string("CALV"));
    }
    stream->state = deskflow::IStream::OutputState::Flushed;
    QVERIFY(events.dispatchEvent(drained));
    const auto queued = queuedClipboardChunks(events);
    QVERIFY(events.dispatchEvent(drained));
    QCOMPARE(queuedClipboardChunks(events), queued);
  }
  QCOMPARE(queuedClipboardChunks(events), size_t(0));
  FakeStream expected;
  auto encode = [&](ClipboardID id, const std::string &bytes) {
    auto size = std::to_string(bytes.size());
    ProtocolUtil::writef(&expected, kMsgDClipboard, id, 0, ChunkType::DataStart, &size);
    for (size_t offset = 0; offset < bytes.size(); offset += chunk) {
      auto data = bytes.substr(offset, chunk);
      ProtocolUtil::writef(&expected, kMsgDClipboard, id, 0, ChunkType::DataChunk, &data);
    }
    std::string end;
    ProtocolUtil::writef(&expected, kMsgDClipboard, id, 0, ChunkType::DataEnd, &end);
  };
  encode(kClipboardClipboard, payload);
  encode(kClipboardSelection, selection.marshall(false));
  QVERIFY(wire == expected.takeOutput());
}

void ServerProxyTests::cancelledClipboardCannotResumeAfterDrain()
{
  RecordingEventQueue events;
  BufferedStream stream;
  TestServerProxy proxy(undereferenceableClient(), &stream, &events);
  Clipboard image;
  setImage(image, std::string(3 * 512 * 1024, 'x'));
  proxy.onClipboardChanged(kClipboardClipboard, &image);
  events.dispatchPosted();
  QVERIFY(stream.takeOutput().size() < 1024 * 1024);
  proxy.onGrabClipboard(kClipboardClipboard);
  setImage(image, "latest-image");
  proxy.onClipboardChanged(kClipboardClipboard, &image);
  stream.takeOutput();
  stream.state = deskflow::IStream::OutputState::Flushed;
  QVERIFY(events.dispatchEvent(Event(EventTypes::StreamOutputFlushed, stream.getEventTarget())));
  events.dispatchPosted();
  const auto output = stream.takeOutput();
  QVERIFY(output.find("latest-image") != std::string::npos);
  QVERIFY(output.size() < 1024);
  stream.state = deskflow::IStream::OutputState::Flushed;
  QVERIFY(events.dispatchEvent(Event(EventTypes::StreamOutputFlushed, stream.getEventTarget())));
  QCOMPARE(queuedClipboardChunks(events), size_t(0));
}

void ServerProxyTests::reconnectedProxyDiscardsOldQueuedImage()
{
  RecordingEventQueue events;
  FakeStream stream;
  // Force the allocator-reuse case: queued events still target this address.
  std::optional<TestServerProxy> proxy;
  Clipboard image;
  setImage(image, "obsolete-image");
  proxy.emplace(undereferenceableClient(), &stream, &events);
  proxy->onClipboardChanged(kClipboardClipboard, &image);
  proxy.reset();
  proxy.emplace(undereferenceableClient(), &stream, &events);
  setImage(image, "fresh-image");
  proxy->onClipboardChanged(kClipboardClipboard, &image);
  events.dispatchPosted();
  const auto output = stream.takeOutput();
  QVERIFY(output.find("obsolete-image") == std::string::npos);
  QVERIFY(output.find("fresh-image") != std::string::npos);
}

void ServerProxyTests::remoteGrabRespectsClipboardSequence_data()
{
  QTest::addColumn<bool>("stale");
  QTest::newRow("stale-grab-retains-current-image") << true;
  QTest::newRow("accepted-grab-cancels-current-image") << false;
}

void ServerProxyTests::remoteGrabRespectsClipboardSequence()
{
  QFETCH(bool, stale);
  Settings::setValue(Settings::Core::FileTransferEnabled, false);
  RecordingEventQueue events;
  deskflow::core::ipc::CoreIpcServer ipc(nullptr);
  auto *memory = new MemoryScreen(&events);
  deskflow::Screen screen(memory, &events);
  MemoryPrimaryClient primary("primary", &screen);
  deskflow::server::Config config(&events);
  QVERIFY(config.addScreen("primary"));
  QVERIFY(config.addScreen("secondary"));
  Server server(config, &primary, &screen, &events);
  auto *stream = new FakeStream;
  auto *peer = new MemoryClientProxy("secondary", stream, &server, &events);
  server.adoptClient(peer);
  events.dispatchPosted();
  stream->takeOutput();
  setImage(memory->clipboard, "current-image");
  IScreen::ClipboardInfo local{kClipboardClipboard, 100};
  QVERIFY(events.dispatchEvent(
      Event(EventTypes::ClipboardGrabbed, primary.getEventTarget(), &local, Event::EventFlags::DontFreeData)
  ));
  QCOMPARE(queuedClipboardChunks(events), size_t(3));
  IScreen::ClipboardInfo remote{kClipboardClipboard, stale ? 99u : 100u};
  QVERIFY(events.dispatchEvent(
      Event(EventTypes::ClipboardGrabbed, peer->getEventTarget(), &remote, Event::EventFlags::DontFreeData)
  ));
  events.dispatchPosted();
  QCOMPARE(stream->takeOutput().find("current-image") != std::string::npos, stale);
}
void ServerProxyTests::remoteFileBeginSurvivesQueuedOwnership_data()
{
  QTest::addColumn<bool>("coalesced");
  QTest::newRow("ownership-dispatched-before-begin") << false;
  QTest::newRow("ownership-and-begin-in-one-input-batch") << true;
}

void ServerProxyTests::remoteFileBeginSurvivesQueuedOwnership()
{
#ifndef Q_OS_WIN
  QSKIP("File copying is currently Windows only");
#endif
  QFETCH(bool, coalesced);
  QTemporaryDir source;
  QTemporaryDir cache;
  QVERIFY(source.isValid() && cache.isValid());
  QFile original(source.filePath("queued-file.txt"));
  QVERIFY(original.open(QIODevice::WriteOnly));
  QCOMPARE(original.write("new clipboard file"), qint64(18));
  original.close();
  QList<QByteArray> frames;
  deskflow::FileTransferSession sender({[&](const QByteArray &frame) { frames.append(frame); }}, source.path());
  sender.startSend({original.fileName()});
  QTRY_VERIFY_WITH_TIMEOUT(
      ([&] {
        sender.pump();
        return !frames.isEmpty();
      })(),
      3000
  );
  Settings::setValue(Settings::Core::FileTransferEnabled, true);
  Settings::setValue(Settings::Security::TlsEnabled, true);
  Settings::setValue(Settings::Server::EnableClipboard, true);
  Settings::setValue(Settings::Core::FileTransferCachePath, cache.path());
  RecordingEventQueue events;
  deskflow::core::ipc::CoreIpcServer ipc(nullptr);
  auto *memory = new MemoryScreen(&events);
  deskflow::Screen screen(memory, &events);
  MemoryPrimaryClient primary("primary", &screen);
  deskflow::server::Config config(&events);
  QVERIFY(config.addScreen("primary"));
  QVERIFY(config.addScreen("secondary"));
  Server server(config, &primary, &screen, &events);
  auto *stream = new FakeStream;
  auto *peer = new ClientProxyFileTransfer("secondary", stream, &server, &events);
  stream->push("DINF" + QByteArray::fromHex("0000 0000 0064 0064 0000 0000 0000").toStdString());
  QVERIFY(events.dispatchEvent(Event(EventTypes::StreamInputReady, stream->getEventTarget())));
  server.adoptClient(peer);
  events.dispatchPosted();
  stream->takeOutput();
  stream->push("FCHL");
  QVERIFY(events.dispatchEvent(Event(EventTypes::StreamInputReady, stream->getEventTarget())));
  QVERIFY(peer->canTransferFiles());
  stream->takeOutput();
  FakeStream encoded;
  ProtocolUtil::writef(&encoded, kMsgCClipboard, kClipboardClipboard, uint32_t(0));
  stream->push(encoded.takeOutput());
  if (!coalesced) {
    QVERIFY(events.dispatchEvent(Event(EventTypes::StreamInputReady, stream->getEventTarget())));
    events.dispatchPosted();
  }
  const auto &begin = frames.front();
  const std::string payload(begin.constData(), begin.size());
  ProtocolUtil::writef(&encoded, "FCDT%s", &payload);
  stream->push(encoded.takeOutput());
  // The real input parser drains both packets before dispatching queued events.
  QVERIFY(events.dispatchEvent(Event(EventTypes::StreamInputReady, stream->getEventTarget())));
  QVERIFY(peer->hasActiveFileTransfer()); // The Begin is queued.
  events.dispatchPosted();
  QVERIFY(peer->hasActiveFileTransfer()); // Accepted ownership must retain its following Begin.
  std::string replies;
  QVERIFY(pumpUntil(events, [&] {
    replies += stream->takeOutput();
    return containsFileFrame(replies, 6, 0);
  }));
  QCOMPARE(memory->writes, 0); // Only Begin was received; no clipboard publication.
}
QTEST_MAIN(ServerProxyTests)
