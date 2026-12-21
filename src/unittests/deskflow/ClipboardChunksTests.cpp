/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 Chris Rizzitello <sithlord48@gmail.com>
 * SPDX-FileCopyrightText: (C) 2015 - 2016 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "ClipboardChunksTests.h"
#include "MockEventQueue.h"

#include "deskflow/Clipboard.h"
#include "deskflow/ClipboardChunk.h"
#include "deskflow/ClipboardImageStatus.h"
#include "deskflow/ProtocolTypes.h"
#include "deskflow/ProtocolUtil.h"
#include "deskflow/StreamChunker.h"
#include "io/IStream.h"

#include <algorithm>
#include <cstring>
#include <deque>
#include <memory>
#include <vector>

namespace {

class MemoryStream : public deskflow::IStream
{
public:
  void push(const std::string &bytes)
  {
    m_queue.push_back(bytes);
  }

  void close() override
  {
    m_queue.clear();
    m_inputShutdown = true;
  }

  uint32_t read(void *buffer, uint32_t n) override
  {
    if (m_inputShutdown || m_queue.empty() || n == 0) {
      return 0;
    }

    auto &front = m_queue.front();
    const size_t take = std::min(static_cast<size_t>(n), front.size());
    if (buffer != nullptr) {
      std::memcpy(buffer, front.data(), take);
    }

    front.erase(0, take);
    if (front.empty()) {
      m_queue.pop_front();
    }

    return static_cast<uint32_t>(take);
  }

  void write(const void *, uint32_t) override
  {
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
    return const_cast<MemoryStream *>(this);
  }

  bool isReady() const override
  {
    return !m_inputShutdown && !m_queue.empty();
  }

  uint32_t getSize() const override
  {
    size_t total = 0;
    for (const auto &chunk : m_queue) {
      total += chunk.size();
    }
    return static_cast<uint32_t>(std::min<size_t>(total, UINT32_MAX));
  }

private:
  std::deque<std::string> m_queue;
  bool m_inputShutdown = false;
};

class BufferWriteStream : public deskflow::IStream
{
public:
  const std::string &str() const
  {
    return m_buffer;
  }

  void close() override
  {
    m_outputShutdown = true;
  }

  uint32_t read(void *, uint32_t) override
  {
    return 0;
  }

  void write(const void *buffer, uint32_t n) override
  {
    if (!m_outputShutdown && n != 0) {
      m_buffer.append(static_cast<const char *>(buffer), n);
    }
  }

  void flush() override
  {
  }

  void shutdownInput() override
  {
  }

  void shutdownOutput() override
  {
    m_outputShutdown = true;
  }

  void *getEventTarget() const override
  {
    return const_cast<BufferWriteStream *>(this);
  }

  bool isReady() const override
  {
    return false;
  }

  uint32_t getSize() const override
  {
    return 0;
  }

private:
  std::string m_buffer;
  bool m_outputShutdown = false;
};

class AsyncWriteStream : public BufferWriteStream
{
public:
  void write(const void *buffer, uint32_t size) override
  {
    ++writeCalls;
    // Matches TCPSocket: rejection generates an event, rather than throwing.
    if (state == OutputState::Failed)
      return;
    BufferWriteStream::write(buffer, size);
    if (state != OutputState::Unknown)
      state = OutputState::Pending;
  }
  void flush() override
  {
    ++blockingFlushCalls;
  }
  OutputState outputState() const override
  {
    return state;
  }

  OutputState state = OutputState::Flushed;
  int writeCalls = 0;
  int blockingFlushCalls = 0;
};

std::unique_ptr<ClipboardChunk> imageSendChunk(bool end = true)
{
  std::unique_ptr<ClipboardChunk> chunk(end ? ClipboardChunk::end(0, 7) : ClipboardChunk::start(0, 7, "4"));
  chunk->imageProgress = {{"id", "image-test"}, {"kind", "image"}, {"received", end ? 4 : 0}, {"total", 4}};
  return chunk;
}

class CapturedClipboardQueue : public MockEventQueue
{
public:
  void addEvent(Event &&event) override
  {
    chunks.emplace_back(static_cast<ClipboardChunk *>(event.getDataObject()));
  }
  std::vector<std::unique_ptr<ClipboardChunk>> chunks;
};

struct ImageSendCapture
{
  std::vector<QJsonObject> statuses;
  deskflow::clipboardimage::SendTracker tracker{[this](QJsonObject status, const QString &state, const QString &error) {
    status.insert("state", state);
    if (!error.isEmpty())
      status.insert("error", error);
    statuses.push_back(status);
  }};
};

std::string encodeClipboardMsg(ClipboardID id, uint32_t seq, uint8_t mark, const std::string &data)
{
  BufferWriteStream stream;
  auto payload = data;
  ProtocolUtil::writef(&stream, kMsgDClipboard + 4, id, seq, mark, &payload);
  return stream.str();
}

} // namespace

void ClipboardChunksTests::initTestCase()
{
  m_log.setFilter(LogLevel::Level::Debug);
}

void ClipboardChunksTests::imageStatusRecognizesBrowserClipboardWithoutIncludingContents()
{
  Clipboard clipboard;
  QVERIFY(clipboard.open(0));
  clipboard.add(IClipboard::Format::HTML, "<img src='private-source'>");
  clipboard.add(IClipboard::Format::Bitmap, "private-pixels");
  clipboard.close();
  const auto data = clipboard.marshall(false);
  const auto status = deskflow::clipboardimage::createStatus(kClipboardClipboard, data);
  QCOMPARE(status.value("kind").toString(), QString("image"));
  QVERIFY(status.value("id").toString().startsWith("image-"));
  QCOMPARE(status.value("total").toInteger(), qint64(data.size()));
  QCOMPARE(status.value("received").toInteger(), qint64(0));
  QCOMPARE(status.size(), 4);
  const auto local = deskflow::clipboardimage::createStatus(kClipboardClipboard, &clipboard);
  QCOMPARE(local.value("kind").toString(), QString("image"));
  QVERIFY(local.value("id") != status.value("id"));
}

void ClipboardChunksTests::imageSendWaitsForCurrentOutputToFlush()
{
  AsyncWriteStream stream;
  ImageSendCapture capture;
  auto chunk = imageSendChunk();
  capture.tracker.send(&stream, chunk.get());
  QCOMPARE(capture.statuses.size(), size_t(1));
  QCOMPARE(capture.statuses.back().value("state").toString(), QString("sending"));
  // A queued notification from an earlier socket flush is insufficient while
  // the newly written DataEnd packet is still buffered.
  capture.tracker.checkOutput(&stream);
  QCOMPARE(capture.statuses.size(), size_t(1));
  stream.state = deskflow::IStream::OutputState::Flushed;
  capture.tracker.checkOutput(&stream);
  QCOMPARE(capture.statuses.size(), size_t(2));
  QCOMPARE(capture.statuses.back().value("state").toString(), QString("completed"));
  capture.tracker.checkOutput(&stream);
  capture.tracker.failed();
  QCOMPARE(capture.statuses.size(), size_t(2));
  QCOMPARE(stream.blockingFlushCalls, 0);
}

void ClipboardChunksTests::imageSendRejectsNonThrowingWriteFailure()
{
  AsyncWriteStream stream;
  stream.state = deskflow::IStream::OutputState::Failed;
  ImageSendCapture capture;
  auto chunk = imageSendChunk();
  capture.tracker.send(&stream, chunk.get());
  QVERIFY(stream.writeCalls > 0);
  QVERIFY(stream.str().empty());
  QCOMPARE(capture.statuses.back().value("state").toString(), QString("failed"));
  QCOMPARE(capture.statuses.back().value("error").toString(), QString("clipboardSendFailed"));
  for (const auto &status : capture.statuses)
    QVERIFY(status.value("state").toString() != "completed");
  stream.state = deskflow::IStream::OutputState::Flushed;
  const auto count = capture.statuses.size();
  capture.tracker.checkOutput(&stream);
  QCOMPARE(capture.statuses.size(), count);
  QCOMPARE(stream.blockingFlushCalls, 0);
}

void ClipboardChunksTests::imageSendDisconnectFailsOnlyPendingTransfer()
{
  AsyncWriteStream stream;
  ImageSendCapture capture;
  auto chunk = imageSendChunk();
  capture.tracker.send(&stream, chunk.get());
  capture.tracker.failed();
  QCOMPARE(capture.statuses.back().value("state").toString(), QString("failed"));
  QCOMPARE(capture.statuses.back().value("error").toString(), QString("clipboardSendFailed"));
  const auto count = capture.statuses.size();
  capture.tracker.failed();
  QCOMPARE(capture.statuses.size(), count);
  // Reconnect/new-copy work must explicitly start a fresh generation.
  chunk->sendGeneration = capture.tracker.begin(0);
  capture.tracker.send(&stream, chunk.get());
  stream.state = deskflow::IStream::OutputState::Flushed;
  capture.tracker.checkOutput(&stream);
  const auto completedCount = capture.statuses.size();
  capture.tracker.failed();
  QCOMPARE(capture.statuses.size(), completedCount);
  QCOMPARE(capture.statuses.back().value("state").toString(), QString("completed"));
}

void ClipboardChunksTests::imageSendUnknownOutputCannotClaimSuccess()
{
  AsyncWriteStream stream;
  stream.state = deskflow::IStream::OutputState::Unknown;
  ImageSendCapture capture;
  auto chunk = imageSendChunk();
  capture.tracker.send(&stream, chunk.get());
  capture.tracker.checkOutput(&stream);
  QCOMPARE(capture.statuses.size(), size_t(1));
  QCOMPARE(capture.statuses.back().value("state").toString(), QString("sending"));
  QCOMPARE(stream.blockingFlushCalls, 0);
}

void ClipboardChunksTests::imageSendIgnoresFlushBeforeEndChunk()
{
  AsyncWriteStream stream;
  ImageSendCapture capture;
  auto chunk = imageSendChunk(false);
  capture.tracker.send(&stream, chunk.get());
  stream.state = deskflow::IStream::OutputState::Flushed;
  capture.tracker.checkOutput(&stream);
  QCOMPARE(capture.statuses.size(), size_t(1));
  QCOMPARE(capture.statuses.back().value("state").toString(), QString("sending"));
  chunk = imageSendChunk();
  capture.tracker.send(&stream, chunk.get());
  QCOMPARE(capture.statuses.back().value("state").toString(), QString("sending"));
  stream.state = deskflow::IStream::OutputState::Flushed;
  capture.tracker.checkOutput(&stream);
  QCOMPARE(capture.statuses.back().value("state").toString(), QString("completed"));
}

void ClipboardChunksTests::imageStatusIgnoresTextFilesAndSelection()
{
  Clipboard clipboard;
  QVERIFY(clipboard.open(0));
  clipboard.add(IClipboard::Format::Text, "text-only");
  clipboard.close();
  QVERIFY(deskflow::clipboardimage::createStatus(kClipboardClipboard, clipboard.marshall()).isEmpty());
  QVERIFY(deskflow::clipboardimage::createStatus(kClipboardClipboard, &clipboard).isEmpty());
  QVERIFY(clipboard.open(0));
  clipboard.add(IClipboard::Format::Bitmap, "pixels");
  clipboard.add(IClipboard::Format::Files, "file-selection");
  clipboard.close();
  QVERIFY(deskflow::clipboardimage::createStatus(kClipboardClipboard, clipboard.marshall()).isEmpty());
  QVERIFY(deskflow::clipboardimage::createStatus(kClipboardClipboard, &clipboard).isEmpty());
  QVERIFY(deskflow::clipboardimage::createStatus(kClipboardSelection, clipboard.marshall(false)).isEmpty());
}

void ClipboardChunksTests::imagePublicationTracksWindowsSelectionAlias()
{
  Clipboard clipboard;
  QVERIFY(clipboard.open(0));
  clipboard.add(IClipboard::Format::Bitmap, "pixels");
  clipboard.close();
  // Selection and clipboard share the native clipboard on Windows. Each actual
  // publication must report ready, including the later selection publication.
  const auto status = deskflow::clipboardimage::createStatus(kClipboardSelection, &clipboard);
#ifdef Q_OS_WIN
  QCOMPARE(status.value("kind").toString(), QString("image"));
#else
  QVERIFY(status.isEmpty());
#endif
  // Sending still reports only the primary clipboard to avoid duplicate progress.
  QVERIFY(deskflow::clipboardimage::createStatus(kClipboardSelection, clipboard.marshall(false)).isEmpty());
  QVERIFY(deskflow::clipboardimage::createStatus(kClipboardEnd, &clipboard).isEmpty());
}

void ClipboardChunksTests::imageStatusRejectsTruncatedPayload()
{
  Clipboard clipboard;
  QVERIFY(clipboard.open(0));
  clipboard.add(IClipboard::Format::Bitmap, "pixels");
  clipboard.close();
  const auto data = clipboard.marshall(false);
  QVERIFY(!deskflow::clipboardimage::createStatus(kClipboardClipboard, data).isEmpty());
  for (size_t size = 0; size < data.size(); ++size)
    QVERIFY(
        deskflow::clipboardimage::createStatus(kClipboardClipboard, std::string_view(data).substr(0, size)).isEmpty()
    );
}

void ClipboardChunksTests::binaryPayloadPreservesWireFormat()
{
  BufferWriteStream stream;
  std::string payload(
      "\0\xff"
      "A",
      3
  );
  ProtocolUtil::writef(&stream, "TEST%1i%s%4i", 1u, &payload, 0x12345678u);
  QCOMPARE(
      stream.str(), std::string(
                        "TEST\x01\0\0\0\x03\0\xff"
                        "A\x12\x34\x56\x78",
                        16
                    )
  );
}

void ClipboardChunksTests::imageProgressDoesNotChangeClipboardWireData()
{
  class CaptureQueue : public MockEventQueue
  {
  public:
    void addEvent(Event &&event) override
    {
      chunks.emplace_back(static_cast<ClipboardChunk *>(event.getDataObject()));
    }
    std::vector<std::unique_ptr<ClipboardChunk>> chunks;
  } events;
  Clipboard clipboard;
  QVERIFY(clipboard.open(0));
  clipboard.add(IClipboard::Format::Bitmap, std::string(600 * 1024, 'x'));
  clipboard.close();
  const auto data = clipboard.marshall(false);
  StreamChunker sender(data, kClipboardClipboard, 7, 0);
  QCOMPARE(sender.postNext(&events, nullptr), size_t(2));
  QVERIFY(!sender.finished());
  QCOMPARE(sender.postNext(&events, nullptr), size_t(2));
  QVERIFY(sender.finished());
  QCOMPARE(events.chunks.size(), size_t(4));
  const auto id = events.chunks.front()->imageProgress.value("id").toString();
  QVERIFY(!id.isEmpty());
  QCOMPARE(events.chunks.front()->imageProgress.value("received").toInteger(), qint64(0));
  QCOMPARE(events.chunks[1]->imageProgress.value("received").toInteger(), qint64(512 * 1024));
  QCOMPARE(events.chunks.back()->imageProgress.value("received").toInteger(), qint64(data.size()));
  BufferWriteStream actual;
  for (const auto &chunk : events.chunks) {
    QCOMPARE(chunk->imageProgress.value("id").toString(), id);
    ClipboardChunk::send(&actual, chunk.get());
  }
  BufferWriteStream expected;
  auto size = std::to_string(data.size());
  auto first = data.substr(0, 512 * 1024);
  auto second = data.substr(512 * 1024);
  std::string empty;
  ProtocolUtil::writef(&expected, kMsgDClipboard, 0, 7, ChunkType::DataStart, &size);
  ProtocolUtil::writef(&expected, kMsgDClipboard, 0, 7, ChunkType::DataChunk, &first);
  ProtocolUtil::writef(&expected, kMsgDClipboard, 0, 7, ChunkType::DataChunk, &second);
  ProtocolUtil::writef(&expected, kMsgDClipboard, 0, 7, ChunkType::DataEnd, &empty);
  QCOMPARE(actual.str(), expected.str());
}

void ClipboardChunksTests::newClipboardCancelsQueuedImage_data()
{
  QTest::addColumn<bool>("partial");
  QTest::addColumn<bool>("replacementImage");
  QTest::newRow("queued-image-to-image") << false << true;
  QTest::newRow("partial-image-to-image") << true << true;
  QTest::newRow("queued-image-to-text") << false << false;
  QTest::newRow("partial-image-to-text") << true << false;
}

void ClipboardChunksTests::newClipboardCancelsQueuedImage()
{
  QFETCH(bool, partial);
  QFETCH(bool, replacementImage);
  CapturedClipboardQueue oldQueue;
  CapturedClipboardQueue newQueue;
  ImageSendCapture capture;
  AsyncWriteStream stream;
  Clipboard oldImage;
  QVERIFY(oldImage.open(0));
  oldImage.add(IClipboard::Format::Bitmap, std::string(600 * 1024, 'x'));
  oldImage.close();
  const auto oldData = oldImage.marshall(false);
  StreamChunker oldSender(oldData, 0, 7, capture.tracker.begin(0));
  while (!oldSender.finished())
    oldSender.postNext(&oldQueue, nullptr);
  const size_t alreadySent = partial ? 2 : 0;
  for (size_t index = 0; index < alreadySent; ++index)
    capture.tracker.send(&stream, oldQueue.chunks[index].get());

  // A new copy sends CCLP immediately; no old DCLP may follow that boundary.
  capture.tracker.cancel(0);
  ProtocolUtil::writef(&stream, kMsgCClipboard, 0, 7);
  const auto boundary = stream.str().size();
  if (replacementImage) {
    Clipboard newImage;
    QVERIFY(newImage.open(0));
    newImage.add(IClipboard::Format::Bitmap, "new-image");
    newImage.close();
    const auto newData = newImage.marshall(false);
    StreamChunker newSender(newData, 0, 7, capture.tracker.begin(0));
    newSender.postNext(&newQueue, nullptr);
  }
  // Deliberately dispatch the old events after the new ownership notification.
  for (size_t index = alreadySent; index < oldQueue.chunks.size(); ++index)
    capture.tracker.send(&stream, oldQueue.chunks[index].get());
  for (const auto &chunk : newQueue.chunks)
    capture.tracker.send(&stream, chunk.get());
  BufferWriteStream expected;
  for (const auto &chunk : newQueue.chunks)
    ClipboardChunk::send(&expected, chunk.get());
  const auto afterCopy = stream.str().substr(boundary);
  QCOMPARE(afterCopy.size(), expected.str().size());
  QVERIFY(afterCopy == expected.str());
  if (partial)
    QVERIFY(std::any_of(capture.statuses.begin(), capture.statuses.end(), [](const auto &status) {
      return status.value("state") == "cancelled";
    }));
}

void ClipboardChunksTests::cancelledImageCannotCompleteAfterFlush()
{
  AsyncWriteStream stream;
  ImageSendCapture capture;
  auto chunk = imageSendChunk();
  chunk->sendGeneration = capture.tracker.begin(0);
  capture.tracker.send(&stream, chunk.get());
  capture.tracker.cancel(0);
  stream.state = deskflow::IStream::OutputState::Flushed;
  capture.tracker.checkOutput(&stream);
  QCOMPARE(capture.statuses.back().value("state").toString(), QString("cancelled"));
  QVERIFY(std::none_of(capture.statuses.begin(), capture.statuses.end(), [](const auto &status) {
    return status.value("state") == "completed";
  }));
}

void ClipboardChunksTests::otherClipboardDoesNotCancelImage()
{
  AsyncWriteStream stream;
  ImageSendCapture capture;
  auto chunk = imageSendChunk();
  chunk->sendGeneration = capture.tracker.begin(kClipboardClipboard);
  capture.tracker.cancel(kClipboardSelection);
  capture.tracker.send(&stream, chunk.get());
  QVERIFY(!stream.str().empty());
  stream.state = deskflow::IStream::OutputState::Flushed;
  capture.tracker.checkOutput(&stream);
  QCOMPARE(capture.statuses.back().value("state").toString(), QString("completed"));
}

void ClipboardChunksTests::failedImageCannotResumeQueuedChunks()
{
  AsyncWriteStream stream;
  ImageSendCapture capture;
  auto start = imageSendChunk(false);
  start->sendGeneration = capture.tracker.begin(0);
  auto end = imageSendChunk();
  end->sendGeneration = start->sendGeneration;
  capture.tracker.send(&stream, start.get());
  capture.tracker.failed();
  const auto output = stream.str();
  const auto count = capture.statuses.size();
  capture.tracker.send(&stream, end.get());
  stream.state = deskflow::IStream::OutputState::Flushed;
  capture.tracker.checkOutput(&stream);
  QCOMPARE(stream.str(), output);
  QCOMPARE(capture.statuses.size(), count);
  QCOMPARE(capture.statuses.back().value("state").toString(), QString("failed"));
}

void ClipboardChunksTests::startFormatData()
{
  ClipboardID id = 0;
  uint32_t sequence = 0;
  std::string mockDataSize("10");
  ClipboardChunk *chunk = ClipboardChunk::start(id, sequence, mockDataSize);
  uint32_t temp_m_chunk;
  memcpy(&temp_m_chunk, &(chunk->m_chunk[1]), 4);

  QCOMPARE(chunk->m_chunk[0], id);
  QCOMPARE(temp_m_chunk, sequence);
  QCOMPARE(chunk->m_chunk[5], ChunkType::DataStart);
  QCOMPARE(chunk->m_chunk[6], '1');
  QCOMPARE(chunk->m_chunk[7], '0');
  QCOMPARE(chunk->m_chunk[8], '\0');
  delete chunk;
}

void ClipboardChunksTests::formatDataChunk()
{
  ClipboardID id = 0;
  uint32_t sequence = 1;
  uint32_t temp_m_chunk;
  std::string mockData("mock data");
  ClipboardChunk *chunk = ClipboardChunk::data(id, sequence, mockData);
  memcpy(&temp_m_chunk, &chunk->m_chunk[1], 4);

  QCOMPARE(chunk->m_chunk[0], id);
  QCOMPARE(temp_m_chunk, sequence);
  QCOMPARE(chunk->m_chunk[5], ChunkType::DataChunk);
  QCOMPARE(chunk->m_chunk[6], 'm');
  QCOMPARE(chunk->m_chunk[7], 'o');
  QCOMPARE(chunk->m_chunk[8], 'c');
  QCOMPARE(chunk->m_chunk[9], 'k');
  QCOMPARE(chunk->m_chunk[10], ' ');
  QCOMPARE(chunk->m_chunk[11], 'd');
  QCOMPARE(chunk->m_chunk[12], 'a');
  QCOMPARE(chunk->m_chunk[13], 't');
  QCOMPARE(chunk->m_chunk[14], 'a');
  QCOMPARE(chunk->m_chunk[15], '\0');

  delete chunk;
}

void ClipboardChunksTests::endFormatData()
{
  ClipboardID id = 1;
  uint32_t sequence = 1;
  uint32_t temp_m_chunk;
  ClipboardChunk *chunk = ClipboardChunk::end(id, sequence);
  memcpy(&temp_m_chunk, &chunk->m_chunk[1], 4);

  QCOMPARE(chunk->m_chunk[0], id);
  QCOMPARE(temp_m_chunk, sequence);
  QCOMPARE(chunk->m_chunk[5], ChunkType::DataEnd);
  QCOMPARE(chunk->m_chunk[6], '\0');

  delete chunk;
}

void ClipboardChunksTests::assembleAllowsDataAtExpectedSizeAndLimit()
{
  MemoryStream stream;
  stream.push(encodeClipboardMsg(0, 7, ChunkType::DataStart, "4"));
  stream.push(encodeClipboardMsg(0, 7, ChunkType::DataChunk, "AB"));
  stream.push(encodeClipboardMsg(0, 7, ChunkType::DataChunk, "CD"));
  stream.push(encodeClipboardMsg(0, 7, ChunkType::DataEnd, ""));

  std::string cached;
  ClipboardID id = kClipboardEnd;
  uint32_t seq = 0;
  ClipboardChunkAssemblyState state;

  QCOMPARE(ClipboardChunk::assemble(&stream, cached, id, seq, state, 4), TransferState::Started);
  QCOMPARE(ClipboardChunk::assemble(&stream, cached, id, seq, state, 4), TransferState::InProgress);
  QCOMPARE(ClipboardChunk::assemble(&stream, cached, id, seq, state, 4), TransferState::InProgress);
  QCOMPARE(ClipboardChunk::assemble(&stream, cached, id, seq, state, 4), TransferState::Finished);

  QCOMPARE(cached, std::string("ABCD"));
  QCOMPARE(id, static_cast<ClipboardID>(0));
  QCOMPARE(seq, static_cast<uint32_t>(7));
  QCOMPARE(ClipboardChunk::getExpectedSize(state), static_cast<size_t>(4));
  QVERIFY(!state.active);
}

void ClipboardChunksTests::assembleRejectsDataBeyondExpectedSize()
{
  MemoryStream stream;
  stream.push(encodeClipboardMsg(0, 7, ChunkType::DataStart, "1"));
  stream.push(encodeClipboardMsg(0, 7, ChunkType::DataChunk, "AA"));

  std::string cached;
  ClipboardID id = kClipboardEnd;
  uint32_t seq = 0;
  ClipboardChunkAssemblyState state;

  QCOMPARE(ClipboardChunk::assemble(&stream, cached, id, seq, state, 1024), TransferState::Started);
  QCOMPARE(ClipboardChunk::assemble(&stream, cached, id, seq, state, 1024), TransferState::Error);
  QVERIFY(cached.empty());
  QCOMPARE(ClipboardChunk::getExpectedSize(state), static_cast<size_t>(0));
  QVERIFY(!state.active);
}

void ClipboardChunksTests::assembleRejectsExpectedSizeBeyondLimit()
{
  MemoryStream stream;
  stream.push(encodeClipboardMsg(0, 7, ChunkType::DataStart, "8"));

  std::string cached;
  ClipboardID id = kClipboardEnd;
  uint32_t seq = 0;
  ClipboardChunkAssemblyState state;

  QCOMPARE(ClipboardChunk::assemble(&stream, cached, id, seq, state, 4), TransferState::Error);
  QVERIFY(cached.empty());
  QCOMPARE(ClipboardChunk::getExpectedSize(state), static_cast<size_t>(0));
  QVERIFY(!state.active);
}

void ClipboardChunksTests::imageSizedHeadersRespectReceiveLimit_data()
{
  QTest::addColumn<quint64>("size");
  QTest::addColumn<quint64>("limit");
  QTest::addColumn<bool>("accepted");
  constexpr quint64 mib = 1024 * 1024;
  // Raw 32-bit pixels plus INFOHEADER and the clipboard wire format header.
  QTest::newRow("full-hd-exceeds-old-limit") << quint64(1920 * 1080 * 4 + 52) << 3 * mib << false;
  QTest::newRow("full-hd-fits-new-limit") << quint64(1920 * 1080 * 4 + 52) << 64 * mib << true;
  QTest::newRow("4k-fits-new-limit") << quint64(3840 * 2160 * 4 + 52) << 64 * mib << true;
  QTest::newRow("exact-limit") << 64 * mib << 64 * mib << true;
  QTest::newRow("over-limit") << 64 * mib + 1 << 64 * mib << false;
}

void ClipboardChunksTests::imageSizedHeadersRespectReceiveLimit()
{
  QFETCH(quint64, size);
  QFETCH(quint64, limit);
  QFETCH(bool, accepted);
  MemoryStream stream;
  stream.push(encodeClipboardMsg(0, 7, ChunkType::DataStart, std::to_string(size)));
  std::string cached;
  ClipboardID id = kClipboardEnd;
  uint32_t sequence = 0;
  ClipboardChunkAssemblyState state;
  QCOMPARE(
      ClipboardChunk::assemble(&stream, cached, id, sequence, state, static_cast<size_t>(limit)),
      accepted ? TransferState::Started : TransferState::Error
  );
  QCOMPARE(state.active, accepted);
  QCOMPARE(state.expectedSize, accepted ? static_cast<size_t>(size) : size_t{0});
  QVERIFY(cached.empty());
}

void ClipboardChunksTests::assembleRecoversAfterRejectedSize()
{
  MemoryStream stream;
  stream.push(encodeClipboardMsg(0, 7, ChunkType::DataStart, "5"));
  stream.push(encodeClipboardMsg(0, 8, ChunkType::DataStart, "4"));
  stream.push(encodeClipboardMsg(0, 8, ChunkType::DataChunk, "next"));
  stream.push(encodeClipboardMsg(0, 8, ChunkType::DataEnd, ""));
  std::string cached("stale");
  ClipboardID id = kClipboardEnd;
  uint32_t sequence = 0;
  ClipboardChunkAssemblyState state;
  QCOMPARE(ClipboardChunk::assemble(&stream, cached, id, sequence, state, 4), TransferState::Error);
  QVERIFY(cached.empty());
  QCOMPARE(ClipboardChunk::assemble(&stream, cached, id, sequence, state, 4), TransferState::Started);
  QCOMPARE(ClipboardChunk::assemble(&stream, cached, id, sequence, state, 4), TransferState::InProgress);
  QCOMPARE(ClipboardChunk::assemble(&stream, cached, id, sequence, state, 4), TransferState::Finished);
  QCOMPARE(cached, std::string("next"));
  QCOMPARE(sequence, uint32_t{8});
}

void ClipboardChunksTests::largeClipboardAssemblesAcrossChunks()
{
  const std::string payload(1920 * 1080 * 4 + 52, '\x7f');
  constexpr size_t limit = 64 * 1024 * 1024;
  constexpr size_t chunkSize = 512 * 1024;
  MemoryStream stream;
  stream.push(encodeClipboardMsg(0, 7, ChunkType::DataStart, std::to_string(payload.size())));
  for (size_t offset = 0; offset < payload.size(); offset += chunkSize) {
    stream.push(encodeClipboardMsg(0, 7, ChunkType::DataChunk, payload.substr(offset, chunkSize)));
  }
  stream.push(encodeClipboardMsg(0, 7, ChunkType::DataEnd, ""));
  std::string cached;
  ClipboardID id = kClipboardEnd;
  uint32_t sequence = 0;
  ClipboardChunkAssemblyState state;
  QCOMPARE(ClipboardChunk::assemble(&stream, cached, id, sequence, state, limit), TransferState::Started);
  for (size_t offset = 0; offset < payload.size(); offset += chunkSize) {
    QCOMPARE(ClipboardChunk::assemble(&stream, cached, id, sequence, state, limit), TransferState::InProgress);
  }
  QCOMPARE(ClipboardChunk::assemble(&stream, cached, id, sequence, state, limit), TransferState::Finished);
  QCOMPARE(cached, payload);
}

QTEST_MAIN(ClipboardChunksTests)
