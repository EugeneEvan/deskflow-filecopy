/*
 * SPDX-FileCopyrightText: (C) 2026 Deskflow FileCopy contributors
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */
#pragma once
#include <QByteArray>
#include <QString>
#include <functional>
#include <memory>
#include <string_view>
#include <vector>

namespace deskflow {
// Owns a single ordinary-user worker. start/cancel/take do no disk work.
class WindowsClipboardImageFile
{
public:
  struct Result
  {
    QString id;
    quint32 sequence = 0;
    QString state;
    QString error;
  };
  using Wake = std::function<void()>;
  WindowsClipboardImageFile(
      QString cacheRoot, quint64 limit, Wake wake = {}, std::function<bool()> desktopAvailable = {}
  );
  ~WindowsClipboardImageFile();
  WindowsClipboardImageFile(const WindowsClipboardImageFile &) = delete;
  WindowsClipboardImageFile &operator=(const WindowsClipboardImageFile &) = delete;
  void start(QString id, quint32 nativeSequence);
  void cancel();
  std::vector<Result> take();

  // Canonical Windows DIB decoding, independent of the native clipboard.
  static QByteArray encodePng(std::string_view dib);

private:
  struct Impl;
  std::shared_ptr<Impl> m_impl;
};
} // namespace deskflow
