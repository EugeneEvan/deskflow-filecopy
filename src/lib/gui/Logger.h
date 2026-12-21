/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2024 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QObject>
#include <atomic>

class QIODevice;

namespace deskflow::gui {

class Logger : public QObject
{
  Q_OBJECT

public:
  static Logger *instance()
  {
    static Logger m;
    return &m;
  }

  static QString readProcessOutput(QIODevice &channel, bool finished = false);
  void handleMessage(const QtMsgType type, const QString &fileLine, const QString &message);

Q_SIGNALS:
  void newLine(const QString &line);

private:
  explicit Logger();
  ~Logger() override;
  void settingChanged(const QString &key);
  std::atomic_bool m_guiDebug{false};
};

} // namespace deskflow::gui
