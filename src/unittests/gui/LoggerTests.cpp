/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 Chris Rizzitello <sithlord48@gmail.com>
 * SPDX-FileCopyrightText: (C) 2024 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "LoggerTests.h"
#include "common/Settings.h"

#include "gui/Logger.h"
#include "gui/widgets/LogWidget.h"

#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QPlainTextEdit>
#include <QSignalSpy>
#include <QTextBlock>
#include <thread>

using namespace deskflow::gui;

void LoggerTests::initTestCase()
{
  QDir dir;
  QVERIFY(dir.mkpath(m_settingsPath));

  QFile oldSettings(m_settingsFile);
  if (oldSettings.exists())
    oldSettings.remove();

  Settings::setSettingsFile(m_settingsFile);
  Settings::setStateFile(m_stateFile);
}

void LoggerTests::newLine()
{
  QSignalSpy spy(Logger::instance(), &Logger::newLine);
  QVERIFY(spy.isValid());

  Settings::setValue(Settings::Log::GuiDebug, true);
  Logger::instance()->handleMessage(QtDebugMsg, "stub", "test");

  QCOMPARE(spy.count(), 1);
  QVERIFY(qvariant_cast<QString>(spy.takeFirst().at(0)).contains("test"));
  Settings::setValue(Settings::Log::GuiDebug, false);
}

void LoggerTests::noNewLine()
{
  bool newLineEmitted = false;

  QSignalSpy spy(Logger::instance(), &Logger::newLine);
  QVERIFY(spy.isValid());

  Settings::setValue(Settings::Log::GuiDebug, false);
  Logger::instance()->handleMessage(QtDebugMsg, "stub", "test");
  QCOMPARE(spy.count(), 0);
  QVERIFY(!newLineEmitted);
}

void LoggerTests::splitUtf8LogLine()
{
  const auto line = QStringLiteral("\u7ba1\u9053\u5df2\u7ed3\u675f\u3002\r\n");
  auto bytes = QByteArray("INFO: ready\n") + line.toUtf8().first(2);
  QBuffer channel(&bytes);
  QVERIFY(channel.open(QIODevice::ReadOnly));
  QCOMPARE(Logger::readProcessOutput(channel), QStringLiteral("INFO: ready\n"));
  bytes += line.toUtf8().mid(2) + "last";
  QCOMPARE(Logger::readProcessOutput(channel), line);
  QCOMPARE(Logger::readProcessOutput(channel, true), QStringLiteral("last"));
}

void LoggerTests::layoutWarningIsDeferred()
{
  LogWidget widget;
  auto *edit = widget.findChild<QPlainTextEdit *>();
  QVERIFY(edit);
  int changes = 0;
  bool nested = false;
  connect(edit, &QPlainTextEdit::textChanged, &widget, [&] {
    if (++changes == 1) {
      // Font fallback can log another warning during the original append.
      Logger::instance()->handleMessage(QtWarningMsg, {}, "font warning");
      nested = edit->toPlainText().contains("font warning");
    }
  });
  widget.appendLine("core warning");
  QCOMPARE(changes, 0);
  QTRY_COMPARE(changes, 2);
  QVERIFY(!nested);
  QVERIFY(edit->toPlainText().startsWith("core warning\n"));
  QVERIFY(edit->toPlainText().endsWith("WARNING: font warning"));
}

void LoggerTests::workerBurstIsBatchedAndBounded()
{
  LogWidget widget;
  auto *edit = widget.findChild<QPlainTextEdit *>();
  QVERIFY(edit);
  QSignalSpy changes(edit, &QPlainTextEdit::textChanged);
  const int limit = edit->maximumBlockCount();
  QVERIFY(limit > 0);
  std::thread worker([limit] {
    for (int i = 0; i < limit + 10; ++i)
      Q_EMIT Logger::instance()->newLine(QString::number(i));
  });
  worker.join();
  QCOMPARE(changes.count(), 0);
  QTRY_COMPARE(edit->document()->lastBlock().text(), QString::number(limit + 9));
  QCOMPARE(edit->blockCount(), limit);
  QCOMPARE(edit->document()->firstBlock().text(), QStringLiteral("10"));
  QVERIFY(changes.count() < limit);
}

QTEST_MAIN(LoggerTests)
