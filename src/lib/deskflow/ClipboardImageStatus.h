/*
 * SPDX-FileCopyrightText: (C) 2026 Deskflow FileCopy contributors
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */
#pragma once

#include "deskflow/ClipboardTypes.h"

#include <QJsonObject>
#include <functional>
#include <string_view>
#include <utility>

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
  // Generations are local queue metadata; clipboard wire sequences remain unchanged.
  uint64_t begin(ClipboardID id);
  void cancel(ClipboardID id);
  void send(deskflow::IStream *stream, ClipboardChunk *chunk);
  void checkOutput(const deskflow::IStream *stream);
  void failed();

private:
  Notify m_notify;
  QJsonObject m_progress;
  uint64_t m_generations[kClipboardEnd] = {};
  ClipboardID m_progressClipboard = kClipboardClipboard;
  bool m_endQueued = false;
};

} // namespace deskflow::clipboardimage
