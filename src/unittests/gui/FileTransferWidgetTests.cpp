/*
 * SPDX-FileCopyrightText: (C) 2026 Deskflow FileCopy contributors
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "FileTransferWidgetTests.h"
#include "gui/widgets/FileTransferWidget.h"

#include <QJsonDocument>
#include <QLabel>
#include <QLocale>
#include <QProgressBar>
#include <QPushButton>
#include <QSignalSpy>

using deskflow::gui::FileTransferWidget;

namespace {
QString
status(const QString &state, quint64 done = 0, quint64 total = 10000, const QString &id = "a", quint64 filesTotal = 0)
{
  const QJsonObject json{
      {"id", id},
      {"state", state},
      {"received", QString::number(done)},
      {"total", QString::number(total)},
      {"filesDone", "3"},
      {"filesTotal", QString::number(filesTotal)},
  };
  return QString::fromUtf8(QJsonDocument(json).toJson(QJsonDocument::Compact));
}

QLabel *statusLabel(FileTransferWidget &widget)
{
  return widget.findChild<QLabel *>(QStringLiteral("fileTransferStatus"));
}

QPushButton *cancelButton(FileTransferWidget &widget)
{
  return widget.findChild<QPushButton *>(QStringLiteral("cancelFileTransfer"));
}

QProgressBar *progress(FileTransferWidget &widget)
{
  return widget.findChild<QProgressBar *>(QStringLiteral("fileTransferProgress"));
}

QString imageStatus(const QString &state, quint64 done = 0, const QString &error = {})
{
  const QJsonObject json{
      {"id", "image-a"},          {"kind", "image"}, {"state", state},
      {"received", qint64(done)}, {"total", 10000},  {"error", error},
  };
  return QString::fromUtf8(QJsonDocument(json).toJson(QJsonDocument::Compact));
}
} // namespace

void FileTransferWidgetTests::idleAndDisabledShowInstructions()
{
  FileTransferWidget widget;
  auto *detail = widget.findChild<QLabel *>(QStringLiteral("fileTransferDetail"));
  QVERIFY(!detail->text().isEmpty());
  QCOMPARE(statusLabel(widget)->text(), FileTransferWidget::tr("File copying is disabled"));
  QVERIFY(cancelButton(widget)->isHidden());
  const auto disabledInstruction = detail->text();
  widget.setAvailable(true);
  QCOMPARE(statusLabel(widget)->text(), FileTransferWidget::tr("No active transfer"));
  QVERIFY(detail->text() != disabledInstruction);
  QCOMPARE(progress(widget)->value(), 0);
  widget.setAvailable(false);
  QCOMPARE(detail->text(), disabledInstruction);
}

void FileTransferWidgetTests::cancelWaitsForStateChange()
{
  FileTransferWidget widget;
  QSignalSpy requests(&widget, &FileTransferWidget::cancelRequested);
  widget.setStatus(status("sending", 1000));
  auto *cancel = cancelButton(widget);
  QVERIFY(!cancel->isHidden());
  QVERIFY(cancel->isEnabled());
  cancel->click();
  QCOMPARE(requests.count(), 1);
  QVERIFY(!cancel->isEnabled());
  QCOMPARE(statusLabel(widget)->text(), FileTransferWidget::tr("Cancelling file transfer..."));
  // An in-flight ACK must not re-enable cancellation or hide its pending state.
  widget.setStatus(status("sending", 2000));
  QTRY_COMPARE(progress(widget)->value(), 200);
  QVERIFY(!cancel->isEnabled());
  QCOMPARE(statusLabel(widget)->text(), FileTransferWidget::tr("Cancelling file transfer..."));
  cancel->click();
  QCOMPARE(requests.count(), 1);
  widget.setStatus(status("cancelled", 2000));
  QVERIFY(cancel->isHidden());
  widget.setStatus(status("sending", 0, 10000, "next"));
  QVERIFY(cancel->isEnabled());
  QCOMPARE(statusLabel(widget)->text(), FileTransferWidget::tr("Sending files"));
}

void FileTransferWidgetTests::terminalStatesUpdatePresentationAndCache()
{
  FileTransferWidget widget;
  QSignalSpy presentations(&widget, &FileTransferWidget::presentationChanged);
  QSignalSpy caches(&widget, &FileTransferWidget::cacheChanged);
  widget.setStatus(status("ready", 10000));
  widget.setStatus(status("ready", 10000));
  QVERIFY(presentations.count() > 0);
  QCOMPARE(caches.count(), 1);
  widget.setCoreStopped();
  widget.setStatus(status("ready", 10000));
  QCOMPARE(caches.count(), 1);
  widget.setStatus(status("completed", 10000, 10000, "sent"));
  widget.setStatus(status("completed", 10000, 10000, "sent"));
  QCOMPARE(caches.count(), 1);
  widget.setStatus(status("failed", 0, 10000, "failed"));
  widget.setStatus(status("failed", 0, 10000, "failed"));
  widget.setStatus(status("ready", 10000, 10000, "another"));
  QCOMPARE(caches.count(), 2);
}

void FileTransferWidgetTests::agentAvailabilityRecoversWithoutStaleSuccess()
{
  FileTransferWidget widget;
  widget.setAvailable(true);
  widget.setStatus(status("ready", 10000));
  widget.setRuntimeAvailability(QStringLiteral(R"({"available":false,"reason":"agentUnavailable"})"));
  QVERIFY(widget.runtimeUnavailable());
  QVERIFY(widget.transferStatus().state.isEmpty());
  QCOMPARE(widget.statusText(), FileTransferWidget::tr("File copying temporarily unavailable"));
  widget.setRuntimeAvailability(QStringLiteral(R"({"available":true,"reason":"available"})"));
  QVERIFY(!widget.runtimeUnavailable());
  QCOMPARE(widget.statusText(), FileTransferWidget::tr("No active transfer"));
  QVERIFY(widget.transferStatus().state.isEmpty());
  widget.setStatus(status("sending", 5000, 10000, "after-recovery"));
  QCOMPARE(widget.transferMetrics().progress, 500);
  widget.setRuntimeAvailability(QStringLiteral(R"({"available":"true","reason":"available"})"));
  QCOMPARE(widget.transferStatus().state, QStringLiteral("sending"));
}

void FileTransferWidgetTests::agentRecoveryAfterCoreDisconnectClearsWarning()
{
  FileTransferWidget widget;
  widget.setAvailable(true);
  widget.setRuntimeAvailability(QStringLiteral(R"({"available":false,"reason":"agentUnavailable"})"));
  widget.setCoreStopped();
  widget.setRuntimeAvailability(QStringLiteral(R"({"available":true,"reason":"available"})"));
  QVERIFY(!widget.runtimeUnavailable());
  QCOMPARE(widget.statusText(), FileTransferWidget::tr("No active transfer"));
}

void FileTransferWidgetTests::agentRecoveryPreservesFailedTransfer()
{
  FileTransferWidget widget;
  widget.setAvailable(true);
  widget.setStatus(status("failed", 5000));
  widget.setRuntimeAvailability(QStringLiteral(R"({"available":false,"reason":"agentUnavailable"})"));
  widget.setRuntimeAvailability(QStringLiteral(R"({"available":true,"reason":"available"})"));
  QCOMPARE(widget.transferStatus().state, QStringLiteral("failed"));
  QCOMPARE(widget.statusText(), FileTransferWidget::tr("File transfer failed"));
}

void FileTransferWidgetTests::invalidatedClipboardDoesNotReplayOldSuccess()
{
  FileTransferWidget widget;
  widget.setAvailable(true);
  widget.setStatus(status("ready", 10000, 10000, "received"));
  widget.clearClipboardResult();
  QVERIFY(widget.transferStatus().state.isEmpty());
  widget.setStatus(status("ready", 10000, 10000, "received"));
  QVERIFY(widget.transferStatus().state.isEmpty());
  widget.setStatus(status("preparing", 0, 0, "next-copy"));
  widget.setStatus(status("completed", 10000, 10000, "next-copy"));
  QCOMPARE(widget.transferStatus().state, QStringLiteral("completed"));
}

void FileTransferWidgetTests::stoppedCoreInterruptsActiveTransfer()
{
  FileTransferWidget widget;
  widget.setStatus(status("receiving", 5000));
  cancelButton(widget)->click();
  widget.setCoreStopped();
  QCOMPARE(statusLabel(widget)->text(), FileTransferWidget::tr("File transfer interrupted"));
  QCOMPARE(progress(widget)->value(), 0);
  QVERIFY(cancelButton(widget)->isHidden());
  QVERIFY(widget.findChild<QLabel *>(QStringLiteral("fileTransferSpeed"))->isHidden());
  // A previously scheduled render must not resurrect the cancelled task.
  QTest::qWait(300);
  QCOMPARE(statusLabel(widget)->text(), FileTransferWidget::tr("File transfer interrupted"));
  widget.setStatus(status("preparing", 0, 0, "new"));
  QCOMPARE(statusLabel(widget)->text(), FileTransferWidget::tr("Preparing files..."));
  QVERIFY(cancelButton(widget)->isEnabled());
  widget.setStatus(status("ready", 10000, 10000, "new"));
  widget.setCoreStopped();
  QCOMPARE(statusLabel(widget)->text(), FileTransferWidget::tr("Files ready to paste"));
}

void FileTransferWidgetTests::unknownFileTotalIsNotShownAsZero()
{
  FileTransferWidget widget;
  widget.setStatus(status("receiving", 0, 0));
  auto *files = widget.findChild<QLabel *>(QStringLiteral("fileTransferFiles"));
  QVERIFY(!files->isHidden());
  QCOMPARE(files->text(), FileTransferWidget::tr("Files received: %1").arg(QLocale().toString(3)));
  QCOMPARE(progress(widget)->value(), 0);
  widget.setStatus(status("ready", 0, 0, "a", 3));
  QCOMPARE(files->text(), FileTransferWidget::tr("Files: %1 / %2").arg(QLocale().toString(3), QLocale().toString(3)));
  QCOMPARE(progress(widget)->value(), 1000);
}

void FileTransferWidgetTests::confirmationMustArriveBeforeFullProgress()
{
  FileTransferWidget widget;
  widget.setStatus(status("receiving", 10000));
  QCOMPARE(progress(widget)->value(), 999);
  QCOMPARE(statusLabel(widget)->text(), FileTransferWidget::tr("Checking received files..."));
  QVERIFY(widget.findChild<QLabel *>(QStringLiteral("fileTransferSpeed"))->isHidden());
  QVERIFY(widget.findChild<QLabel *>(QStringLiteral("fileTransferRemaining"))->isHidden());
  QVERIFY(!cancelButton(widget)->isHidden());
  widget.setStatus(status("ready", 10000));
  QCOMPARE(progress(widget)->value(), 1000);
  QVERIFY(cancelButton(widget)->isHidden());
}

void FileTransferWidgetTests::invalidStatusKeepsCurrentTransfer()
{
  FileTransferWidget widget;
  widget.setStatus(status("sending", 5000));
  QTest::ignoreMessage(QtWarningMsg, "invalid file transfer status from core ipc");
  widget.setStatus(QStringLiteral("not json"));
  QTest::ignoreMessage(QtWarningMsg, "invalid file transfer state or counters from core ipc");
  widget.setStatus(QStringLiteral(R"({"state":"sending","received":"invalid"})"));
  QCOMPARE(statusLabel(widget)->text(), FileTransferWidget::tr("Sending files"));
  QCOMPARE(progress(widget)->value(), 500);
  QVERIFY(cancelButton(widget)->isEnabled());
}

void FileTransferWidgetTests::stoppedProgressExpiresSpeedEstimate()
{
  FileTransferWidget widget;
  widget.setStatus(status("sending"));
  auto *speed = widget.findChild<QLabel *>(QStringLiteral("fileTransferSpeed"));
  auto *remaining = widget.findChild<QLabel *>(QStringLiteral("fileTransferRemaining"));
  const auto noSpeed = FileTransferWidget::tr("Speed: --");
  const auto noRemaining = FileTransferWidget::tr("Remaining: --");
  QTest::qWait(150);
  widget.setStatus(status("sending", 1000));
  QTRY_VERIFY_WITH_TIMEOUT(speed->text() != noSpeed, 1000);
  QVERIFY(remaining->text() != noRemaining);
  // The core sends no more ACKs. The widget's own timer must expire the estimate.
  QTRY_COMPARE_WITH_TIMEOUT(speed->text(), noSpeed, 3000);
  QCOMPARE(remaining->text(), noRemaining);
  QCOMPARE(progress(widget)->value(), 100);
}

void FileTransferWidgetTests::errorsArePlainText()
{
  FileTransferWidget widget;
  const QString error = QStringLiteral("<b>filename</b> could not be read");
  const QJsonObject json{{"id", "error"}, {"state", "failed"}, {"error", error}};
  widget.setStatus(QString::fromUtf8(QJsonDocument(json).toJson()));
  auto *detail = widget.findChild<QLabel *>(QStringLiteral("fileTransferDetail"));
  QCOMPARE(detail->text(), error);
  QCOMPARE(detail->textFormat(), Qt::PlainText);
}

void FileTransferWidgetTests::imageTransferHidesFileControls()
{
  FileTransferWidget widget;
  QSignalSpy cancellations(&widget, &FileTransferWidget::cancelRequested);
  widget.setStatus(imageStatus("sending", 5000));
  QVERIFY(cancelButton(widget)->isHidden());
  cancelButton(widget)->click();
  QCOMPARE(cancellations.count(), 0);
  QVERIFY(widget.findChild<QLabel *>(QStringLiteral("fileTransferFiles"))->isHidden());
  QCOMPARE(widget.statusText(), FileTransferWidget::tr("Sending image"));
  QCOMPARE(progress(widget)->value(), 500);
  widget.setStatus(imageStatus("receiving", 10000));
  QCOMPARE(widget.statusText(), FileTransferWidget::tr("Publishing received image..."));
  QCOMPARE(progress(widget)->value(), 999);
  QVERIFY(cancelButton(widget)->isHidden());
}

void FileTransferWidgetTests::imageCompletionDoesNotRefreshFileCache()
{
  FileTransferWidget widget;
  QSignalSpy caches(&widget, &FileTransferWidget::cacheChanged);
  widget.setStatus(imageStatus("ready", 10000));
  QCOMPARE(caches.count(), 0);
  QCOMPARE(widget.statusText(), FileTransferWidget::tr("Image received, ready to paste"));
  QCOMPARE(progress(widget)->value(), 1000);
  widget.clearClipboardResult();
  widget.setStatus(imageStatus("ready", 10000));
  QVERIFY(widget.transferStatus().state.isEmpty());
  widget.setStatus(imageStatus("completed", 10000));
  QCOMPARE(widget.statusText(), FileTransferWidget::tr("Image sent"));
  QCOMPARE(
      widget.detailText(),
      FileTransferWidget::tr(
          "Local sending finished. Wait until the receiving computer reports that the image is ready."
      )
  );
  QCOMPARE(caches.count(), 0);
  widget.setStatus(status("ready", 10000, 10000, "file-after-image"));
  QCOMPARE(caches.count(), 1);
}

void FileTransferWidgetTests::pngImageCompletionRefreshesFileCache()
{
  FileTransferWidget widget;
  QSignalSpy caches(&widget, &FileTransferWidget::cacheChanged);
  const auto ready =
      QStringLiteral(R"({"id":"image-png","kind":"image","state":"ready","received":0,"total":0,"imageFile":true})");
  widget.setStatus(ready);
  QCOMPARE(caches.count(), 1);
  QCOMPARE(widget.detailText(), FileTransferWidget::tr("Press Ctrl+V in an application or folder to paste the image."));
  widget.setStatus(ready);
  QCOMPARE(caches.count(), 1);
}

void FileTransferWidgetTests::imageTransferSurvivesFileAgentAvailabilityChanges()
{
  FileTransferWidget widget;
  widget.setRuntimeAvailability(QStringLiteral(R"({"available":false,"reason":"agentStarting"})"));
  widget.setStatus(imageStatus("receiving", 5000));
  QVERIFY(!widget.runtimeUnavailable());
  QCOMPARE(widget.statusText(), FileTransferWidget::tr("Receiving image"));
  widget.setAvailable(false);
  widget.setRuntimeAvailability(QStringLiteral(R"({"available":false,"reason":"agentUnavailable"})"));
  QCOMPARE(widget.transferStatus().state, QStringLiteral("receiving"));
  QCOMPARE(progress(widget)->value(), 500);
  widget.setStatus(imageStatus("ready", 10000));
  widget.setRuntimeAvailability(QStringLiteral(R"({"available":true,"reason":"available"})"));
  QCOMPARE(widget.statusText(), FileTransferWidget::tr("Image received, ready to paste"));
  widget.clearClipboardResult();
  QCOMPARE(widget.statusText(), FileTransferWidget::tr("File copying is disabled"));
}

void FileTransferWidgetTests::imageFailurePreservesDetails()
{
  FileTransferWidget widget;
  const QString error = QStringLiteral("<b>Image clipboard publication failed</b>");
  widget.setStatus(imageStatus("failed", 10000, error));
  QCOMPARE(widget.statusText(), FileTransferWidget::tr("Image transfer failed"));
  auto *detail = widget.findChild<QLabel *>(QStringLiteral("fileTransferDetail"));
  QCOMPARE(detail->text(), error);
  QCOMPARE(detail->textFormat(), Qt::PlainText);
  QVERIFY(!detail->isHidden());
  QVERIFY(cancelButton(widget)->isHidden());
}

void FileTransferWidgetTests::imageFailureCodesHaveHelpfulDetails_data()
{
  QTest::addColumn<QString>("error");
  QTest::addColumn<QString>("detail");
  QTest::newRow(
      "clipboard-publication"
  ) << QStringLiteral("clipboardWriteFailed")
    << FileTransferWidget::tr("Could not write the received image to the clipboard. Copy the image again to retry.");
  QTest::newRow("network-send") << QStringLiteral("clipboardSendFailed")
                                << FileTransferWidget::tr(
                                       "Could not send the image. Check the connection, then copy the image again."
                                   );
  QTest::newRow("image-too-large") << QStringLiteral("clipboardTooLarge")
                                   << FileTransferWidget::tr(
                                          "The image exceeds the clipboard size limit. Copy a smaller image or "
                                          "increase the limit in the server configuration."
                                      );
  for (const auto *code : {"imageFileUnavailable", "imageFileFailed"})
    QTest::newRow(code) << QString::fromLatin1(code)
                        << FileTransferWidget::tr(
                               "The image is available in applications, but its PNG file could not be prepared. "
                               "Check the file cache and available space, then copy the image again."
                           );
}

void FileTransferWidgetTests::imageFailureCodesHaveHelpfulDetails()
{
  QFETCH(QString, error);
  QFETCH(QString, detail);
  FileTransferWidget widget;
  widget.setStatus(imageStatus("failed", 0, error));
  QCOMPARE(widget.detailText(), detail);
  QCOMPARE(widget.statusText(), FileTransferWidget::tr("Image transfer failed"));
}

void FileTransferWidgetTests::imageUnknownSizeHidesByteCounts()
{
  FileTransferWidget widget;
  widget.setStatus(QStringLiteral(R"({"id":"image-unknown","kind":"image","state":"receiving","received":0,"total":0})")
  );
  QVERIFY(widget.findChild<QLabel *>(QStringLiteral("fileTransferBytes"))->isHidden());
  QVERIFY(!progress(widget)->isTextVisible());
  QCOMPARE(widget.statusText(), FileTransferWidget::tr("Receiving image"));
  widget.setStatus(QStringLiteral(R"({"id":"image-unknown","kind":"image","state":"ready","received":0,"total":0})"));
  QVERIFY(widget.findChild<QLabel *>(QStringLiteral("fileTransferBytes"))->isHidden());
  QCOMPARE(widget.statusText(), FileTransferWidget::tr("Image received, ready to paste"));
  QCOMPARE(progress(widget)->value(), 1000);
}

void FileTransferWidgetTests::stoppedCoreInterruptsImageTransfer()
{
  FileTransferWidget widget;
  widget.setStatus(imageStatus("receiving", 5000));
  widget.setCoreStopped();
  QCOMPARE(widget.statusText(), FileTransferWidget::tr("Image transfer interrupted"));
  QVERIFY(widget.interrupted());
  QVERIFY(cancelButton(widget)->isHidden());
  QCOMPARE(progress(widget)->value(), 0);
}

QTEST_MAIN(FileTransferWidgetTests)
