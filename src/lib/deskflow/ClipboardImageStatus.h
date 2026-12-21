/*
 * SPDX-FileCopyrightText: (C) 2026 Deskflow FileCopy contributors
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */
#pragma once

#include "deskflow/ClipboardTypes.h"
#include "deskflow/StreamChunker.h"

#include <QJsonObject>
#include <functional>
#include <string_view>
#include <utility>
#include <vector>

class IClipboard;
class ClipboardChunk;
namespace deskflow {
class IStream;
}

namespace deskflow::clipboardimage {

// Local presentation metadata only; never added to the legacy clipboard wire format.
bool isImage(const IClipboard *clipboard);
QJsonObject createStatus(ClipboardID id, std::string_view data);
QJsonObject createStatus(ClipboardID id, const IClipboard *clipboard);
void notify(QJsonObject status, const QString &state, const QString &error = {});

// Lives with a connection and runs on its event thread. Socket errors are
// asynchronous; a successful write() alone cannot complete an image transfer.
class SendTracker
{
public:
  using Notify = std::function<void(QJsonObject, const QString &, const QString &)>;
  explicit SendTracker(Notify notifier = notify) : m_notify(std::move(notifier))
  {
  }
  SendTracker(IEventQueue *events, void *target, const deskflow::IStream *stream)
      : m_notify(notify),
        m_events(events),
        m_target(target),
        m_stream(stream)
  {
  }
  void queueClipboard(std::string data, ClipboardID id, uint32_t sequence);
  // Generations are local queue metadata; clipboard wire sequences remain unchanged.
  uint64_t begin(ClipboardID id);
  void cancel(ClipboardID id);
  void send(deskflow::IStream *stream, ClipboardChunk *chunk);
  void checkOutput(const deskflow::IStream *stream);
  void failed();

private:
  Notify m_notify;
  IEventQueue *m_events = nullptr;
  void *m_target = nullptr;
  const deskflow::IStream *m_stream = nullptr;
  // One receiver assembly buffer per connection. Never interleave IDs.
  // Replacement cancels the previous job of the same ID before enqueuing.
  std::vector<StreamChunker> m_pending;
  size_t m_posted = 0;
  QJsonObject m_progress;
  uint64_t m_generations[kClipboardEnd] = {};
  ClipboardID m_progressClipboard = kClipboardClipboard;
  bool m_endQueued = false;
};

} // namespace deskflow::clipboardimage
