/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2013 - 2016 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "deskflow/ClipboardTypes.h"

#include <QJsonObject>
#include <string>

class IEventQueue;

class StreamChunker
{
public:
  StreamChunker(std::string data, ClipboardID id, uint32_t sequence, uint64_t generation);

  // Post one bounded batch. The caller waits for dispatch and nonblocking
  // transport drain before requesting another batch.
  size_t postNext(IEventQueue *events, void *eventTarget);
  ClipboardID id() const
  {
    return m_id;
  }
  bool finished() const
  {
    return m_offset == m_data.size();
  }

private:
  std::string m_data;
  ClipboardID m_id;
  uint32_t m_sequence;
  uint64_t m_generation;
  QJsonObject m_status;
  size_t m_offset = 0;
};
