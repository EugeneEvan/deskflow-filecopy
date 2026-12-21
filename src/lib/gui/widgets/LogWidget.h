/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 - 2026 Chris Rizzitello <sithlord48@gmail.com>
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QObject>
#include <QWidget>
#include <memory>

class QPlainTextEdit;

class LogWidget : public QWidget
{
  Q_OBJECT
public:
  explicit LogWidget(QWidget *parent = nullptr);
  ~LogWidget() override;
  void appendLine(const QString &msg);
  void findNext(const QString &text);
  void findPrevious(const QString &text);
  void scrollToBottom() const;

Q_SIGNALS:
  void linesAppended();

private:
  struct PendingLines;
  void flushLines();

  QPlainTextEdit *m_textLog = nullptr;
  std::shared_ptr<PendingLines> m_pending;
};
