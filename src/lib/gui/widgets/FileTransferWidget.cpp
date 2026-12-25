/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow FileCopy contributors
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "FileTransferWidget.h"

#include <QEvent>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QLabel>
#include <QLocale>
#include <QProgressBar>
#include <QPushButton>
#include <QVBoxLayout>

#include <limits>

namespace deskflow::gui {
namespace {
QString formatBytes(quint64 bytes)
{
  return QLocale().formattedDataSize(static_cast<qint64>(qMin<quint64>(bytes, (std::numeric_limits<qint64>::max)())));
}
} // namespace

FileTransferWidget::FileTransferWidget(QWidget *parent)
    : QWidget(parent),
      m_group(new QGroupBox(this)),
      m_statusLabel(new QLabel(m_group)),
      m_detailLabel(new QLabel(m_group)),
      m_progress(new QProgressBar(m_group)),
      m_bytesLabel(new QLabel(m_group)),
      m_filesLabel(new QLabel(m_group)),
      m_speedLabel(new QLabel(m_group)),
      m_remainingLabel(new QLabel(m_group)),
      m_cancelButton(new QPushButton(m_group))
{
  setObjectName(QStringLiteral("fileTransferWidget"));
  m_statusLabel->setObjectName(QStringLiteral("fileTransferStatus"));
  m_detailLabel->setObjectName(QStringLiteral("fileTransferDetail"));
  m_progress->setObjectName(QStringLiteral("fileTransferProgress"));
  m_bytesLabel->setObjectName(QStringLiteral("fileTransferBytes"));
  m_filesLabel->setObjectName(QStringLiteral("fileTransferFiles"));
  m_speedLabel->setObjectName(QStringLiteral("fileTransferSpeed"));
  m_remainingLabel->setObjectName(QStringLiteral("fileTransferRemaining"));
  m_cancelButton->setObjectName(QStringLiteral("cancelFileTransfer"));

  auto *layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->addWidget(m_group);
  auto *panelLayout = new QVBoxLayout(m_group);
  panelLayout->setSpacing(5);
  panelLayout->setContentsMargins(10, 12, 10, 6);
  setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);
  auto *header = new QHBoxLayout;
  header->addWidget(m_statusLabel, 1);
  header->addWidget(m_cancelButton, 0, Qt::AlignTop);
  panelLayout->addLayout(header);
  panelLayout->addWidget(m_progress);

  auto *metrics = new QGridLayout;
  metrics->setColumnStretch(0, 1);
  metrics->setColumnStretch(1, 1);
  metrics->setHorizontalSpacing(20);
  metrics->addWidget(m_bytesLabel, 0, 0);
  metrics->addWidget(m_filesLabel, 0, 1);
  metrics->addWidget(m_speedLabel, 1, 0);
  metrics->addWidget(m_remainingLabel, 1, 1);
  panelLayout->addLayout(metrics);
  panelLayout->addWidget(m_detailLabel);
  for (auto *label : {m_statusLabel, m_detailLabel, m_bytesLabel, m_filesLabel, m_speedLabel, m_remainingLabel}) {
    label->setWordWrap(true);
    label->setTextFormat(Qt::PlainText);
    label->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    label->setMinimumWidth(0);
  }
  auto statusFont = m_statusLabel->font();
  statusFont.setBold(true);
  m_statusLabel->setFont(statusFont);
  m_progress->setRange(0, 1000);
  m_progress->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

  m_clock.start();
  m_timer.setInterval(250);
  connect(&m_timer, &QTimer::timeout, this, &FileTransferWidget::updateDisplay);
  connect(m_cancelButton, &QPushButton::clicked, this, [this] {
    if (!m_model.status().active() || m_model.status().image() || m_cancelling)
      return;
    m_cancelling = true;
    updateDisplay();
    Q_EMIT cancelRequested();
  });
  updateProgressPalette();
  updateDisplay();
}

void FileTransferWidget::setAvailable(bool enabled)
{
  if (m_available == enabled)
    return;
  m_available = enabled;
  updateDisplay();
}

void FileTransferWidget::setStatus(const QString &json)
{
  QJsonParseError error;
  const auto document = QJsonDocument::fromJson(json.toUtf8(), &error);
  if (error.error != QJsonParseError::NoError || !document.isObject()) {
    qWarning("invalid file transfer status from core ipc");
    return;
  }
  const auto object = document.object();
  if (!m_invalidatedResultState.isEmpty() && object.value(QStringLiteral("id")).toString() == m_invalidatedResultId &&
      object.value(QStringLiteral("state")).toString() == m_invalidatedResultState)
    return;
  const auto previousId = m_model.status().id;
  const auto previousKind = m_model.status().kind;
  const auto previousState = m_model.status().state;
  if (!m_model.update(document.object(), m_clock.elapsed())) {
    qWarning("invalid file transfer state or counters from core ipc");
    return;
  }

  const auto status = m_model.status();
  if (status.id != m_invalidatedResultId) {
    m_invalidatedResultId.clear();
    m_invalidatedResultState.clear();
  }
  const bool changed = previousId != status.id || previousKind != status.kind || previousState != status.state;
  m_interrupted = false;
  m_interruptedImage = false;
  if (changed)
    m_cancelling = false;
  if (status.active()) {
    if (!m_timer.isActive())
      m_timer.start();
  } else {
    m_timer.stop();
  }
  // Frequent ACKs update the model; the timer bounds redraws and also expires
  // stale speed estimates when the core stops reporting progress.
  if (changed || !status.active())
    updateDisplay();

  if ((!status.image() || status.imageFile) && status.state == "ready" && (!m_hasReady || m_lastReadyId != status.id)) {
    m_hasReady = true;
    m_lastReadyId = status.id;
    Q_EMIT cacheChanged();
  }
}

const FileTransferProgressModel::Status &FileTransferWidget::transferStatus() const
{
  return m_model.status();
}

FileTransferProgressModel::Metrics FileTransferWidget::transferMetrics() const
{
  return m_model.metrics(m_clock.elapsed());
}

QString FileTransferWidget::statusText() const
{
  return m_statusLabel->text();
}

QString FileTransferWidget::transferSizeText() const
{
  return m_bytesLabel->text();
}

QString FileTransferWidget::detailText() const
{
  return m_detailLabel->text();
}

bool FileTransferWidget::runtimeUnavailable() const
{
  return !m_model.status().image() && !m_interruptedImage &&
         (m_runtimeReason == "agentStarting" || m_runtimeReason == "agentUnavailable");
}

void FileTransferWidget::clearClipboardResult()
{
  const auto &status = m_model.status();
  if (status.state != "ready" && status.state != "completed")
    return;
  m_invalidatedResultId = status.id;
  m_invalidatedResultState = status.state;
  m_model.reset();
  updateDisplay();
}

void FileTransferWidget::setRuntimeAvailability(const QString &json)
{
  const auto document = QJsonDocument::fromJson(json.toUtf8());
  if (!document.isObject() || !document.object().value(QStringLiteral("available")).isBool())
    return;
  const auto object = document.object();
  const auto available = object.value(QStringLiteral("available")).toBool();
  const auto reason = object.value(QStringLiteral("reason")).toString();
  if (reason != "available" && reason != "disabled" && reason != "agentStarting" && reason != "agentUnavailable")
    return;
  const auto nextReason = available ? QString() : reason;
  if (m_runtimeReason == nextReason)
    return;
  m_runtimeReason = nextReason;
  // Images use the regular clipboard channel, independently of the file agent.
  if (m_model.status().image() || m_interruptedImage) {
    updateDisplay();
    return;
  }
  // Clear results from the old agent, but retain an interrupted task's failure
  // so successful agent recovery is not mistaken for a successful transfer.
  m_timer.stop();
  if (m_model.status().state != "failed")
    m_model.reset();
  m_cancelling = false;
  m_interrupted = false;
  updateDisplay();
}

void FileTransferWidget::setCoreStopped()
{
  const bool hadRuntimeReason = !m_runtimeReason.isEmpty();
  m_runtimeReason.clear();
  m_timer.stop();
  if (!m_model.status().active()) {
    if (hadRuntimeReason)
      updateDisplay();
    return;
  }
  m_interruptedImage = m_model.status().image();
  m_model.reset();
  m_cancelling = false;
  m_interrupted = true;
  updateDisplay();
}

void FileTransferWidget::changeEvent(QEvent *event)
{
  QWidget::changeEvent(event);
  if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange)
    updateProgressPalette();
  if (event->type() == QEvent::FontChange) {
    auto statusFont = font();
    statusFont.setBold(true);
    m_statusLabel->setFont(statusFont);
  }
  if (event->type() == QEvent::LanguageChange || event->type() == QEvent::LocaleChange ||
      event->type() == QEvent::FontChange)
    updateDisplay();
}

void FileTransferWidget::updateProgressPalette()
{
  auto colors = palette();
  colors.setColor(QPalette::Highlight, QColor(QStringLiteral("#b2bac4")));
  colors.setColor(QPalette::HighlightedText, QColor(QStringLiteral("#20252b")));
  m_progress->setPalette(colors);
}

QString FileTransferWidget::formatDuration(quint64 seconds) const
{
  if (seconds >= 3600)
    return tr("%1 h %2 min").arg(seconds / 3600).arg((seconds % 3600) / 60);
  if (seconds >= 60)
    return tr("%1 min %2 s").arg(seconds / 60).arg(seconds % 60);
  return tr("%1 s").arg(seconds);
}

void FileTransferWidget::updateDisplay()
{
  const auto &status = m_model.status();
  const auto &state = status.state;
  const bool image = status.image();
  const auto metrics = m_model.metrics(m_clock.elapsed());
  m_group->setTitle(tr("Current transfer"));
  m_cancelButton->setText(tr("Cancel transfer"));
  m_cancelButton->setVisible(status.active() && !image);
  m_cancelButton->setEnabled(status.active() && !image && !m_cancelling);
  m_progress->setValue(metrics.progress);
  m_progress->setFormat(QStringLiteral("%p%"));
  m_progress->setTextVisible(!state.isEmpty() && (!image || status.bytesTotal > 0));

  QString message;
  QString detail;
  if (runtimeUnavailable()) {
    message = tr("File copying temporarily unavailable");
    detail =
        m_runtimeReason == "agentStarting"
            ? tr("Waiting for the signed-in desktop. File copying will recover automatically.")
            : tr("The file agent is unavailable. Retrying automatically; keyboard and mouse sharing can continue.");
  } else if (m_interrupted) {
    message = m_interruptedImage ? tr("Image transfer interrupted") : tr("File transfer interrupted");
    detail =
        m_interruptedImage
            ? tr("The connection stopped before the image transfer finished. Reconnect, then copy the image again.")
            : tr("The connection stopped before the transfer finished. Reconnect, then copy the files again.");
  } else if (state.isEmpty()) {
    message = m_available ? tr("No active transfer") : tr("File copying is disabled");
    detail = m_available ? tr("Copy files or folders on either computer. Paste after the receiving computer is ready.")
                         : tr("Enable file copying in Settings > File transfer on both Windows computers.");
  } else if (state == "preparing") {
    message = tr("Preparing files...");
    detail = tr("Scanning files before transfer. Speed and remaining time will appear after transfer starts.");
  } else if (status.transferring()) {
    if (image)
      message = state == "sending"            ? tr("Sending image")
                : status.awaitingCompletion() ? tr("Publishing received image...")
                                              : tr("Receiving image");
    else if (status.awaitingCompletion())
      message = state == "sending" ? tr("Waiting for confirmation...") : tr("Checking received files...");
    else if (status.bytesTotal == 0)
      message =
          state == "sending" ? tr("Sending empty files and folders...") : tr("Receiving empty files and folders...");
    else
      message = state == "sending" ? tr("Sending files") : tr("Receiving files");
    detail = image ? tr("Wait until the receiving computer reports that the image is ready before pasting.")
             : state == "sending" ? tr("Wait until the receiving computer is ready before pasting.")
                                  : tr("Wait until the transfer finishes before pasting.");
  } else if (state == "ready") {
    message = image ? tr("Image received, ready to paste") : tr("Files ready to paste");
    detail = status.imageFile ? tr("Press Ctrl+V in an application or folder to paste the image.")
             : image          ? tr("Image received. Press Ctrl+V in the destination application to paste.")
                              : tr("Files received. Press Ctrl+V in the destination folder to paste.");
  } else if (state == "completed") {
    message = image ? tr("Image sent") : tr("Files sent");
    detail = image ? tr("Local sending finished. Wait until the receiving computer reports that the image is ready.")
                   : tr("Files sent. Paste on the receiving computer when it reports that files are ready.");
  } else if (state == "cancelled") {
    message = tr("File transfer cancelled");
    detail = status.error.isEmpty() ? tr("Copy the files again when you are ready to retry.") : status.error;
  } else {
    message = image ? tr("Image transfer failed") : tr("File transfer failed");
    if (image && status.error == "clipboardWriteFailed")
      detail = tr("Could not write the received image to the clipboard. Copy the image again to retry.");
    else if (image && status.error == "clipboardSendFailed")
      detail = tr("Could not send the image. Check the connection, then copy the image again.");
    else if (image && status.error == "clipboardTooLarge")
      detail =
          tr("The image exceeds the clipboard size limit. Copy a smaller image or increase the limit in the server "
             "configuration.");
    else if (image && (status.error == "imageFileUnavailable" || status.error == "imageFileFailed"))
      detail =
          tr("The image is available in applications, but its PNG file could not be prepared. "
             "Check the file cache and available space, then copy the image again.");
    else if (!image && status.error == "User file agent unavailable; transfer cancelled")
      detail = tr("The file agent stopped. Copy the files again after it recovers.");
    else if (!image && status.error == "Connection closed")
      detail = tr("The connection stopped before the transfer finished. Reconnect, then copy the files again.");
    else
      detail = status.error.isEmpty() ? tr("The transfer could not finish. Check the connection and try copying again.")
                                      : status.error;
  }
  if (m_cancelling)
    message = tr("Cancelling file transfer...");

  const bool showCounts = !state.isEmpty() && state != "preparing";
  m_bytesLabel->setVisible(showCounts && (!image || status.bytesTotal > 0));
  m_filesLabel->setVisible(showCounts && status.hasFileCounts);
  m_bytesLabel->setText(tr("Size: %1 / %2").arg(formatBytes(status.bytesDone), formatBytes(status.bytesTotal)));
  if (status.filesTotal > 0)
    m_filesLabel->setText(
        tr("Files: %1 / %2").arg(QLocale().toString(status.filesDone), QLocale().toString(status.filesTotal))
    );
  else if (state == "receiving" || state == "ready")
    m_filesLabel->setText(tr("Files received: %1").arg(QLocale().toString(status.filesDone)));
  else
    m_filesLabel->setText(tr("Files: %1").arg(QLocale().toString(status.filesDone)));

  const bool showEstimates = status.transferring() && !status.awaitingCompletion() && status.bytesTotal > 0;
  m_speedLabel->setVisible(showEstimates);
  m_remainingLabel->setVisible(showEstimates);
  m_speedLabel->setText(
      metrics.bytesPerSecond
          ? tr("Speed: %1/s")
                .arg(formatBytes(
                    static_cast<quint64>(
                        qMin(*metrics.bytesPerSecond, static_cast<double>((std::numeric_limits<qint64>::max)()))
                    )
                ))
          : tr("Speed: --")
  );
  m_remainingLabel->setText(
      metrics.secondsRemaining ? tr("%1 remaining").arg(formatDuration(*metrics.secondsRemaining)) : tr("Remaining: --")
  );
  m_statusLabel->setText(message);
  m_detailLabel->setText(detail);
  m_detailLabel->setVisible(runtimeUnavailable() || m_interrupted || state == "failed" || !status.error.isEmpty());
  m_statusLabel->setToolTip(detail);
  m_progress->setVisible(!state.isEmpty());
  m_progress->setAccessibleName(message);
  m_progress->setAccessibleDescription(detail);
  Q_EMIT presentationChanged();
}

} // namespace deskflow::gui
