/*
 * SPDX-FileCopyrightText: (C) 2026 Deskflow FileCopy contributors
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */
#include "deskflow/ClipboardImageStatus.h"
#include "deskflow/ClipboardChunk.h"
#include "deskflow/IClipboard.h"
#include "deskflow/ipc/CoreIpc.h"
#include "deskflow/ipc/CoreIpcServer.h"
#include "io/IStream.h"
#include <QJsonDocument>
#include <QUuid>
#include <atomic>

namespace deskflow::clipboardimage {
namespace {
uint64_t nextSendGeneration()
{
  // A new connection can reuse a proxy address while its predecessor's
  // events are still queued. Their generation must never match the new job.
  static std::atomic<uint64_t> next{1};
  return next.fetch_add(1, std::memory_order_relaxed);
}

QJsonObject makeStatus(quint64 total)
{
  return {
      {QStringLiteral("id"), QStringLiteral("image-") + QUuid::createUuid().toString(QUuid::WithoutBraces)},
      {QStringLiteral("kind"), QStringLiteral("image")},
      {QStringLiteral("received"), qint64(0)},
      {QStringLiteral("total"), qint64(total)}
  };
}

uint32_t read32(std::string_view data, size_t offset)
{
  const auto *bytes = reinterpret_cast<const unsigned char *>(data.data() + offset);
  return (uint32_t(bytes[0]) << 24) | (uint32_t(bytes[1]) << 16) | (uint32_t(bytes[2]) << 8) | bytes[3];
}
} // namespace

QJsonObject createStatus(ClipboardID id, std::string_view data)
{
  if (id != kClipboardClipboard || data.size() < 4)
    return {};
  const auto formats = read32(data, 0);
  if (formats > (data.size() - 4) / 8)
    return {};
  bool image = false;
  bool files = false;
  size_t offset = 4;
  for (uint32_t index = 0; index < formats; ++index) {
    if (data.size() - offset < 8)
      return {};
    const auto format = read32(data, offset);
    const auto length = read32(data, offset + 4);
    offset += 8;
    if (length > data.size() - offset)
      return {};
    image = image || format == static_cast<uint32_t>(IClipboard::Format::Bitmap);
    files = files || format == static_cast<uint32_t>(IClipboard::Format::Files);
    offset += length;
  }
  return image && !files && offset == data.size() ? makeStatus(data.size()) : QJsonObject{};
}

bool isImage(const IClipboard *clipboard)
{
  if (!clipboard || !clipboard->open(0))
    return false;
  const bool image = clipboard->has(IClipboard::Format::Bitmap) && !clipboard->has(IClipboard::Format::Files);
  clipboard->close();
  return image;
}

QJsonObject createStatus(ClipboardID id, const IClipboard *clipboard)
{
#ifdef Q_OS_WIN
  // Windows publishes both protocol clipboard IDs to the same native clipboard.
  // The later selection write must refresh the ready state and its sequence too.
  if (id == kClipboardSelection)
    id = kClipboardClipboard;
#endif
  if (id != kClipboardClipboard)
    return {};
  // Publication needs no extra copy of the bitmap merely to count its bytes.
  return isImage(clipboard) ? makeStatus(0) : QJsonObject{};
}

void notify(QJsonObject status, const QString &state, const QString &error)
{
  if (status.isEmpty() || !core::ipc::CoreIpcServer::available())
    return;
  status.insert(QStringLiteral("state"), state);
  if (!error.isEmpty())
    status.insert(QStringLiteral("error"), error);
  ipcSendToClient(
      QStringLiteral("fileTransfer"), QString::fromUtf8(QJsonDocument(status).toJson(QJsonDocument::Compact)), true
  );
}

void SendTracker::queueClipboard(std::string data, ClipboardID id, uint32_t sequence)
{
  const auto generation = begin(id);
  m_pending.emplace_back(std::move(data), id, sequence, generation);
  checkOutput(m_stream);
}

uint64_t SendTracker::begin(ClipboardID id)
{
  cancel(id);
  return m_generations[id];
}

void SendTracker::cancel(ClipboardID id)
{
  m_generations[id] = nextSendGeneration();
  if (!m_progress.isEmpty() && m_progressClipboard == id) {
    m_notify(m_progress, QStringLiteral("cancelled"), {});
    m_progress = {};
    m_endQueued = false;
  }
  const bool active = !m_pending.empty() && m_pending.front().id() == id;
  std::erase_if(m_pending, [id](const auto &job) { return job.id() == id; });
  if (active) {
    m_posted = 0;
    checkOutput(m_stream);
  }
}

void SendTracker::send(deskflow::IStream *stream, ClipboardChunk *chunk)
{
  const auto id = static_cast<ClipboardID>(chunk->m_chunk[0]);
  if (chunk->sendGeneration != m_generations[id])
    return;
  if (!chunk->imageProgress.isEmpty()) {
    m_progress = chunk->imageProgress;
    m_progressClipboard = id;
    m_endQueued = chunk->m_chunk[5] == ChunkType::DataEnd;
  }
  try {
    ClipboardChunk::send(stream, chunk);
  } catch (...) {
    failed();
    throw;
  }
  if (!m_pending.empty()) {
    --m_posted;
    if (m_posted == 0 && m_pending.front().finished())
      m_pending.erase(m_pending.begin());
  }
  if (!chunk->imageProgress.isEmpty())
    m_notify(m_progress, QStringLiteral("sending"), {});
  checkOutput(stream);
}

void SendTracker::checkOutput(const deskflow::IStream *stream)
{
  if (m_progress.isEmpty() && m_pending.empty())
    return;
  const auto state = stream->outputState();
  if (state == deskflow::IStream::OutputState::Failed) {
    failed();
    return;
  }
  if (state == deskflow::IStream::OutputState::Pending)
    return;
  if (m_endQueued && state == deskflow::IStream::OutputState::Flushed) {
    m_notify(m_progress, QStringLiteral("completed"), {});
    m_progress = {};
    m_endQueued = false;
  }
  // A stale flush can arrive between posting and dispatch. Only one batch
  // may own queue slots, including on transports with immediate writes.
  if (m_posted == 0 && !m_pending.empty())
    m_posted = m_pending.front().postNext(m_events, m_target);
}

void SendTracker::failed()
{
  for (auto &generation : m_generations)
    generation = nextSendGeneration();
  m_pending.clear();
  m_posted = 0;
  if (!m_progress.isEmpty())
    m_notify(m_progress, QStringLiteral("failed"), QStringLiteral("clipboardSendFailed"));
  m_progress = {};
  m_endQueued = false;
}
} // namespace deskflow::clipboardimage
