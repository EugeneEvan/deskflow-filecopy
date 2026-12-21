/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2013 - 2016 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "deskflow/StreamChunker.h"

#include "base/Event.h"
#include "base/IEventQueue.h"
#include "base/Log.h"
#include "deskflow/ClipboardChunk.h"
#include "deskflow/ClipboardImageStatus.h"

#include <string_view>
#include <utility>

StreamChunker::StreamChunker(std::string data, ClipboardID id, uint32_t sequence, uint64_t generation)
    : m_data(std::move(data)),
      m_id(id),
      m_sequence(sequence),
      m_generation(generation),
      m_status(deskflow::clipboardimage::createStatus(m_id, m_data))
{
}

size_t StreamChunker::postNext(IEventQueue *events, void *eventTarget)
{
  constexpr size_t chunkSize = 512 * 1024;
  size_t posted = 0;
  auto post = [&](ClipboardChunk *chunk) {
    chunk->sendGeneration = m_generation;
    chunk->imageProgress = m_status;
    events->addEvent(Event(EventTypes::ClipboardSending, eventTarget, chunk));
    ++posted;
  };

  if (m_offset == 0)
    post(ClipboardChunk::start(m_id, m_sequence, std::to_string(m_data.size())));

  const auto bytes = std::string_view(m_data).substr(m_offset, chunkSize);
  m_offset += bytes.size();
  if (!m_status.isEmpty())
    m_status.insert(QStringLiteral("received"), qint64(m_offset));
  post(ClipboardChunk::data(m_id, m_sequence, bytes));

  if (finished()) {
    post(ClipboardChunk::end(m_id, m_sequence));
    LOG_DEBUG("queued clipboard size=%zu", m_data.size());
  }
  return posted;
}
