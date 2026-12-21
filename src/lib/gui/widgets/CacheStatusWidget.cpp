/*
 * SPDX-FileCopyrightText: (C) 2026 Deskflow FileCopy contributors
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */
#include "CacheStatusWidget.h"

#include "common/FileTransferCache.h"
#include "common/Settings.h"

#include <QDir>
#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>

namespace deskflow::gui {

QDateTime cacheCleanupCutoff(const QString &period, const QDateTime &last, const QDateTime &now)
{
  if (!last.isValid() || !now.isValid() || last >= now)
    return {};
  if (period == QStringLiteral("daily") && last.addDays(1) <= now)
    return now.addDays(-1);
  if (period == QStringLiteral("weekly") && last.addDays(7) <= now)
    return now.addDays(-7);
  if (period == QStringLiteral("monthly") && last.addMonths(1) <= now)
    // A month ending on February 29 can have started on January 31.
    return std::max(last, now.addMonths(-1));
  return {};
}

struct CacheStatusWidget::Work
{
  std::atomic_bool cancelled{false};
  std::atomic_bool done{false};
  FileTransferCache::Usage usage;
  QString error;
  QDateTime cleanedAt;
  QString cleanupError;
};

CacheStatusWidget::CacheStatusWidget(QWidget *parent) : QWidget(parent)
{
  setObjectName(QStringLiteral("cacheStatusWidget"));
  auto *layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(4);
  setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);
  auto *heading = new QHBoxLayout;
  m_title = new QLabel(this);
  auto font = m_title->font();
  font.setBold(true);
  m_title->setFont(font);
  m_manage = new QPushButton(this);
  m_manage->setObjectName(QStringLiteral("manageFileCache"));
  m_usageLabel = new QLabel(this);
  m_usageLabel->setObjectName(QStringLiteral("cacheSummary"));
  m_usageLabel->setTextFormat(Qt::PlainText);
  m_usageLabel->setWordWrap(true);
  heading->addWidget(m_title);
  heading->addWidget(m_usageLabel, 1);
  heading->addWidget(m_manage);
  layout->addLayout(heading);
  m_pathLabel = new QLabel(this);
  m_pathLabel->setObjectName(QStringLiteral("cacheFolder"));
  m_pathLabel->setTextFormat(Qt::PlainText);
  m_pathLabel->setWordWrap(true);
  m_pathLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
  m_pathLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  layout->addWidget(m_pathLabel);
  m_timer = new QTimer(this);
  m_timer->setInterval(100);
  connect(m_timer, &QTimer::timeout, this, &CacheStatusWidget::finishInspection);
  connect(m_manage, &QPushButton::clicked, this, &CacheStatusWidget::manageRequested);
#ifdef Q_OS_WIN
  auto *schedule = new QTimer(this);
  schedule->setTimerType(Qt::VeryCoarseTimer);
  connect(schedule, &QTimer::timeout, this, [this] {
    if (!m_work && cleanupDue(QDateTime::currentDateTimeUtc()).isValid())
      refresh();
  });
  schedule->start(std::chrono::minutes(15));
  connect(Settings::instance(), &Settings::settingsChanged, this, [this](const QString &key) {
    if (key == Settings::Core::FileTransferCacheCleanup || key == Settings::Core::FileTransferCachePath ||
        key == Settings::Core::FileTransferEnabled) {
      // Give a newly selected folder or retention policy a full period before its first cleanup.
      Settings::setValue(Settings::Gui::FileTransferCacheLastCleanup, {});
      refresh();
    }
  });
#endif
  refresh();
}

QDateTime CacheStatusWidget::cleanupDue(const QDateTime &now) const
{
#ifdef Q_OS_WIN
  const auto period = Settings::value(Settings::Core::FileTransferCacheCleanup).toString();
  if (period == QStringLiteral("off") || !Settings::value(Settings::Core::FileTransferEnabled).toBool())
    return {};
  const auto last =
      QDateTime::fromString(Settings::value(Settings::Gui::FileTransferCacheLastCleanup).toString(), Qt::ISODateWithMs);
  if (!last.isValid() || last > now) {
    Settings::setValue(Settings::Gui::FileTransferCacheLastCleanup, now.toString(Qt::ISODateWithMs));
    return {};
  }
  return cacheCleanupCutoff(period, last, now);
#else
  Q_UNUSED(now)
  return {};
#endif
}

CacheStatusWidget::~CacheStatusWidget()
{
  if (m_work)
    m_work->cancelled = true;
}

void CacheStatusWidget::refresh()
{
  // Coalesce refreshes and discard a stale result if the folder changed during a scan.
  if (m_work) {
    m_pending = true;
    m_work->cancelled = true;
    return;
  }
  m_pending = false;
  m_inspected = false;
  m_error.clear();
  m_path = Settings::value(Settings::Core::FileTransferCachePath).toString();
  m_limitGiB =
      std::clamp(Settings::value(Settings::Core::FileTransferCacheLimitGiB).toInt(), 1, FileTransferCache::maxLimitGiB);
  try {
    if (m_path.isEmpty())
      m_path = FileTransferCache::defaultRoot();
    m_work = std::make_shared<Work>();
    updateText();
    // The worker owns only its result and path, never this widget or any Qt UI object.
    const auto now = QDateTime::currentDateTimeUtc();
    const auto cutoff = cleanupDue(now);
    std::thread([work = m_work, path = m_path, cutoff, now] {
      const auto cancelled = [work] { return work->cancelled.load(); };
      if (cutoff.isValid() && !cancelled()) {
        try {
          const auto result = FileTransferCache::cleanBefore(path, cutoff, {}, cancelled);
          if (result.errors.isEmpty())
            work->cleanedAt = now;
          else
            work->cleanupError = result.errors.first();
        } catch (const std::exception &error) {
          // A transfer or a busy clipboard defers cleanup without masking the usage display.
          work->cleanupError = QString::fromUtf8(error.what());
        }
      }
      try {
        work->usage = FileTransferCache::inspect(path, cancelled);
      } catch (const std::exception &error) {
        work->error = QString::fromUtf8(error.what());
      }
      work->done = true;
    }).detach();
    m_timer->start();
  } catch (const std::exception &error) {
    m_error = QString::fromUtf8(error.what());
    m_work.reset();
    updateText();
  }
}

void CacheStatusWidget::finishInspection()
{
  if (!m_work || !m_work->done)
    return;
  m_timer->stop();
  const auto work = std::move(m_work);
  if (m_pending) {
    refresh();
    return;
  }
  if (work->cleanedAt.isValid())
    Settings::setValue(Settings::Gui::FileTransferCacheLastCleanup, work->cleanedAt.toString(Qt::ISODateWithMs));
  if (!work->cleanupError.isEmpty())
    qDebug() << "Automatic file cache cleanup deferred:" << work->cleanupError;
  m_error = work->error;
  m_bytes = work->usage.bytes;
  m_inspected = m_error.isEmpty();
  updateText();
}

void CacheStatusWidget::updateText()
{
  m_title->setText(tr("Received file cache"));
  m_manage->setText(tr("Manage cache..."));
  m_pathLabel->setText(m_path.isEmpty() ? tr("Default cache folder") : QDir::toNativeSeparators(m_path));
  m_pathLabel->setToolTip(m_pathLabel->text());
  m_pathLabel->setAccessibleName(tr("Cache folder"));
  m_pathLabel->setVisible(!m_error.isEmpty());
  m_manage->setToolTip(m_pathLabel->text());
  if (m_work) {
    m_usageLabel->setText(tr("Inspecting cache..."));
  } else if (!m_error.isEmpty()) {
    m_usageLabel->setText(tr("Cannot read cache usage: %1").arg(m_error));
  } else if (m_inspected) {
    m_usageLabel->setText(
        tr("%1 used / %2 GiB limit").arg(QLocale().formattedDataSize(static_cast<qint64>(m_bytes))).arg(m_limitGiB)
    );
  }
}

void CacheStatusWidget::changeEvent(QEvent *event)
{
  QWidget::changeEvent(event);
  if (event->type() == QEvent::LanguageChange)
    updateText();
}

} // namespace deskflow::gui
