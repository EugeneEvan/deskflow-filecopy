/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 - 2026 Chris Rizzitello <sithlord48@gmail.com>
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "LogWidget.h"

#include <gui/Logger.h>
#include <gui/StyleUtils.h>

#include <QPlainTextEdit>
#include <QScrollBar>
#include <QStringList>
#include <QVBoxLayout>
#include <mutex>

namespace {
constexpr int kLogLimit = 10000;
constexpr int kBatchSize = 128;
} // namespace

// A Qt warning can arrive on any thread, including from the font engine while
// appending another line. Only queue data here, never touch the text document.
struct LogWidget::PendingLines
{
  explicit PendingLines(LogWidget *widget) : target(widget)
  {
  }

  void append(const QString &line)
  {
    std::scoped_lock lock(mutex);
    if (!target)
      return;
    if (lines.size() == kLogLimit)
      lines.removeFirst();
    lines.append(line);
    if (!scheduled) {
      scheduled = true;
      QMetaObject::invokeMethod(target, &LogWidget::flushLines, Qt::QueuedConnection);
    }
  }

  std::mutex mutex;
  LogWidget *target;
  QStringList lines;
  bool scheduled = false;
};

LogWidget::LogWidget(QWidget *parent)
    : QWidget{parent},
      m_textLog{new QPlainTextEdit(this)},
      m_pending{std::make_shared<PendingLines>(this)}
{
  m_textLog->setReadOnly(true);
  m_textLog->setMaximumBlockCount(kLogLimit);
  m_textLog->setLineWrapMode(QPlainTextEdit::NoWrap);
  m_textLog->setFont(fixedFont());

  auto layout = new QVBoxLayout;
  layout->setContentsMargins(0, 0, 0, 0);
  layout->addWidget(m_textLog);

  setLayout(layout);

  connect(
      deskflow::gui::Logger::instance(), &deskflow::gui::Logger::newLine, this,
      [pending = m_pending](const QString &line) { pending->append(line); }, Qt::DirectConnection
  );
}

LogWidget::~LogWidget()
{
  // A worker may still be inside the direct connection during teardown.
  std::scoped_lock lock(m_pending->mutex);
  m_pending->target = nullptr;
}

void LogWidget::appendLine(const QString &msg)
{
  m_pending->append(msg);
}

void LogWidget::flushLines()
{
  QStringList batch;
  {
    std::scoped_lock lock(m_pending->mutex);
    while (batch.size() < kBatchSize && !m_pending->lines.isEmpty())
      batch.append(m_pending->lines.takeFirst());
  }

  // Keep the single wake-up claimed until layout and scrolling have finished.
  m_textLog->appendPlainText(batch.join(QLatin1Char('\n')));
  Q_EMIT linesAppended();

  std::scoped_lock lock(m_pending->mutex);
  if (m_pending->lines.isEmpty())
    m_pending->scheduled = false;
  else
    QMetaObject::invokeMethod(this, &LogWidget::flushLines, Qt::QueuedConnection);
}

void LogWidget::findNext(const QString &text)
{
  if (text.isEmpty())
    return;

  if (!m_textLog->find(text)) {
    m_textLog->moveCursor(QTextCursor::Start);
    m_textLog->find(text);
  }
}

void LogWidget::findPrevious(const QString &text)
{
  if (text.isEmpty())
    return;

  if (!m_textLog->find(text, QTextDocument::FindBackward)) {
    m_textLog->moveCursor(QTextCursor::End);
    m_textLog->find(text, QTextDocument::FindBackward);
  }
}

void LogWidget::scrollToBottom() const
{
  auto sb = m_textLog->verticalScrollBar();
  sb->setValue(sb->maximum());
}
