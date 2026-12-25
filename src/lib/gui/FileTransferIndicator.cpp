/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow FileCopy contributors
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "FileTransferIndicator.h"

#include <QImage>
#include <QPainter>
#include <QPainterPath>
#include <QStringList>
#include <QSystemTrayIcon>

#include <algorithm>
#include <cmath>

#ifdef Q_OS_WIN
#include <QGuiApplication>
#include <QLabel>
#include <QMenu>
#include <QScreen>
#include <QToolTip>
#include <qt_windows.h>

#include <ShObjIdl.h>
#endif

namespace deskflow::gui {
namespace {
#ifdef Q_OS_WIN
// Explorer can keep the text captured on hover even after NIM_MODIFY.
// Use one passive window during a transfer, returning to the shell on leave.
class TransferHover final : public QObject
{
public:
  TransferHover(QSystemTrayIcon &tray, FileTransferIndicator &indicator, const std::function<QRect()> &hoveredIcon)
      : QObject(&tray), m_tray(tray)
  {
    m_tip.setWindowFlags(
        Qt::ToolTip | Qt::FramelessWindowHint | Qt::WindowTransparentForInput | Qt::WindowDoesNotAcceptFocus
    );
    m_tip.setAttribute(Qt::WA_ShowWithoutActivating);
    m_tip.setTextFormat(Qt::PlainText);
    m_tip.setFont(QToolTip::font());
    m_tip.setPalette(QToolTip::palette());
    m_tip.setBackgroundRole(QPalette::ToolTipBase);
    m_tip.setForegroundRole(QPalette::ToolTipText);
    m_tip.setFrameShape(QFrame::Box);
    m_tip.setMargin(5);
    m_timer.setInterval(100);
    connect(&m_timer, &QTimer::timeout, this, [this, hoveredIcon] { sample(hoveredIcon()); });
    connect(&tray, &QSystemTrayIcon::activated, this, [this] {
      m_dismissed = true;
      dismiss();
    });
    connect(&indicator, &FileTransferIndicator::toolTipChanged, this, [this, &indicator](const QString &text) {
      m_text = text;
      m_active = indicator.animationRunning();
      if (!m_active && (!m_tip.isVisible() || indicator.visualState() == FileTransferIndicator::VisualState::Idle)) {
        dismiss();
        return;
      }
      if (!m_timer.isActive())
        m_timer.start();
      if (m_icon.isEmpty())
        m_tray.setToolTip(m_text);
      else if (m_tip.isVisible())
        present();
    });
  }

private:
  void sample(const QRect &icon)
  {
    if (icon.isEmpty()) {
      m_dismissed = false;
      if (!m_icon.isEmpty())
        dismiss();
      return;
    }
    if (m_dismissed || (m_tray.contextMenu() && m_tray.contextMenu()->isVisible())) {
      dismiss();
      return;
    }
    // Require a second sample so passing across the taskbar doesn't flash a tip.
    if (m_icon != icon) {
      m_icon = icon;
      m_tray.setToolTip({});
      if (m_tip.isVisible())
        present();
      return;
    }
    if (!m_tip.isVisible())
      present();
  }

  void present()
  {
    auto *screen = QGuiApplication::screenAt(m_icon.center());
    if (!screen)
      return;
    const auto bounds = screen->geometry();
    m_tip.setText(m_text);
    m_tip.adjustSize();
    // Keep the left edge steady as the speed and byte counts change width.
    m_tip.setMinimumWidth(m_tip.width());
    const int x = m_icon.center().x() - m_tip.width() / 2;
    int y = m_icon.top() - m_tip.height() - 6;
    if (y < bounds.top())
      y = m_icon.bottom() + 6;
    m_tip.move(qBound(bounds.left(), x, qMax(bounds.left(), bounds.right() - m_tip.width() + 1)), y);
    if (!m_tip.isVisible())
      m_tip.show();
  }

  void dismiss()
  {
    m_icon = {};
    if (m_tip.isVisible()) {
      m_tip.hide();
      m_tip.setMinimumWidth(0);
    }
    m_tray.setToolTip(m_text);
    if (!m_active) {
      m_timer.stop();
      m_dismissed = false;
    }
  }

  QSystemTrayIcon &m_tray;
  QTimer m_timer;
  QLabel m_tip;
  QRect m_icon;
  QString m_text;
  bool m_active = false;
  bool m_dismissed = false;
};
#endif

void paintBadge(QPainter &painter, const QRectF &bounds, bool failed)
{
  painter.save();
  painter.setRenderHint(QPainter::Antialiasing);
  painter.setPen(QPen(QColor(32, 37, 43, 180), bounds.width() * 0.07));
  painter.setBrush(failed ? QColor(154, 64, 72) : QColor(68, 137, 92));
  painter.drawEllipse(bounds);
  painter.translate(bounds.topLeft());
  painter.scale(bounds.width(), bounds.height());
  painter.setPen(QPen(Qt::white, 0.13, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
  if (failed) {
    painter.drawLine(QPointF(0.32, 0.32), QPointF(0.68, 0.68));
    painter.drawLine(QPointF(0.68, 0.32), QPointF(0.32, 0.68));
  } else {
    QPainterPath check;
    check.moveTo(0.24, 0.51);
    check.lineTo(0.43, 0.69);
    check.lineTo(0.76, 0.32);
    painter.setBrush(Qt::NoBrush);
    painter.drawPath(check);
  }
  painter.restore();
}
} // namespace

struct FileTransferIndicator::NativeTaskbar
{
#ifdef Q_OS_WIN
  HRESULT apartmentResult = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  ITaskbarList3 *taskbar = nullptr;

  NativeTaskbar()
  {
    if (FAILED(apartmentResult) && apartmentResult != RPC_E_CHANGED_MODE) {
      qWarning("could not initialize file transfer taskbar COM apartment");
      return;
    }
    const auto result = CoCreateInstance(
        __uuidof(TaskbarList), nullptr, CLSCTX_INPROC_SERVER, __uuidof(ITaskbarList3),
        reinterpret_cast<void **>(&taskbar)
    );
    if (FAILED(result)) {
      qWarning("could not create file transfer taskbar interface");
      return;
    }
    if (FAILED(taskbar->HrInit())) {
      qWarning("could not initialize file transfer taskbar interface");
      taskbar->Release();
      taskbar = nullptr;
    }
  }

  ~NativeTaskbar()
  {
    if (taskbar)
      taskbar->Release();
    if (SUCCEEDED(apartmentResult))
      CoUninitialize();
  }
#endif
};

FileTransferIndicator::FileTransferIndicator(QObject *parent) : QObject(parent)
{
  m_timer.setInterval(40);
  m_timer.setTimerType(Qt::PreciseTimer);
  connect(&m_timer, &QTimer::timeout, this, &FileTransferIndicator::updateIcon);
}

FileTransferIndicator::~FileTransferIndicator()
{
  setWindowId(0);
}

void FileTransferIndicator::bindTrayIcon(QSystemTrayIcon &tray, const std::function<QRect()> &hoveredIcon)
{
  connect(this, &FileTransferIndicator::iconChanged, &tray, &QSystemTrayIcon::setIcon);
#ifdef Q_OS_WIN
  new TransferHover(tray, *this, hoveredIcon);
#else
  Q_UNUSED(hoveredIcon)
  connect(this, &FileTransferIndicator::toolTipChanged, &tray, &QSystemTrayIcon::setToolTip);
#endif
}

void FileTransferIndicator::apply(
    const FileTransferProgressModel::Status &status, const FileTransferProgressModel::Metrics &metrics,
    const QString &summary, const QString &detail
)
{
  if (!m_connected)
    return;
  if (!m_suppressedState.isEmpty() && status.id == m_suppressedId &&
      (status.state == m_suppressedState || (m_suppressTask && !status.active())))
    return;

  auto state = VisualState::Idle;
  if (status.state == "preparing")
    state = VisualState::Preparing;
  else if (status.transferring())
    state = status.awaitingCompletion() || status.bytesTotal == 0 ? VisualState::Verifying : VisualState::Transferring;
  else if (status.state == "ready")
    state = VisualState::Ready;
  else if (status.state == "completed")
    state = VisualState::Completed;
  else if (status.state == "failed")
    state = VisualState::Failed;

  const int progress = state == VisualState::Ready || state == VisualState::Completed ? 1000
                       : state == VisualState::Transferring ? std::clamp(metrics.progress, 0, 999)
                                                            : 0;
  const bool stateChanged = m_state != state;
  const bool appearanceChanged = stateChanged || m_progress != progress;
  if (status.active() && (!m_animationClock.isValid() || m_status.id != status.id))
    m_animationClock.start();
  m_status = status;
  m_state = state;
  m_progress = progress;
  m_summary = summary;
  m_detail = detail;
  m_suppressedId.clear();
  m_suppressedState.clear();
  m_suppressTask = false;

  if (status.active()) {
    if (!m_timer.isActive())
      m_timer.start();
  } else {
    m_timer.stop();
    m_animationClock.invalidate();
  }
  if (appearanceChanged) {
    updateIcon();
    updateTaskbar();
  }
  updateToolTip(stateChanged);
}

void FileTransferIndicator::setBaseIcon(const QIcon &icon)
{
  m_baseIcon = icon;
  updateIcon();
}

void FileTransferIndicator::setConnectionToolTip(const QString &text)
{
  m_connectionToolTip = text;
  updateToolTip();
}

void FileTransferIndicator::setConnected(bool connected)
{
  if (m_connected == connected)
    return;
  m_connected = connected;
  if (!connected && m_state != VisualState::Failed)
    invalidate();
}

void FileTransferIndicator::clipboardChanged()
{
  if (m_state == VisualState::Ready || m_state == VisualState::Completed)
    clear();
}

void FileTransferIndicator::acknowledgeFailure()
{
  if (m_state == VisualState::Failed)
    clear();
}

void FileTransferIndicator::clear()
{
  if (!m_status.state.isEmpty()) {
    m_suppressedId = m_status.id;
    m_suppressedState = m_status.state;
  }
  m_status = {};
  m_state = VisualState::Idle;
  m_progress = 0;
  m_animationClock.invalidate();
  m_summary.clear();
  m_detail.clear();
  m_timer.stop();
  updateIcon();
  updateToolTip();
  updateTaskbar();
}

void FileTransferIndicator::invalidate()
{
  clear();
  m_suppressTask = true;
}

void FileTransferIndicator::setWindowId(WId windowId)
{
  if (m_windowId == windowId)
    return;
#ifdef Q_OS_WIN
  if (m_nativeTaskbar && m_nativeTaskbar->taskbar && IsWindow(reinterpret_cast<HWND>(m_windowId))) {
    m_nativeTaskbar->taskbar->SetProgressState(reinterpret_cast<HWND>(m_windowId), TBPF_NOPROGRESS);
    m_nativeTaskbar->taskbar->SetOverlayIcon(reinterpret_cast<HWND>(m_windowId), nullptr, L"");
  }
#endif
  m_windowId = windowId;
  updateTaskbar();
}

void FileTransferIndicator::refreshTaskbar()
{
  m_nativeTaskbar.reset();
  updateTaskbar();
}

FileTransferIndicator::VisualState FileTransferIndicator::visualState() const
{
  return m_state;
}

FileTransferIndicator::TaskbarState FileTransferIndicator::taskbarState() const
{
  switch (m_state) {
  case VisualState::Preparing:
  case VisualState::Verifying:
    return TaskbarState::Indeterminate;
  case VisualState::Transferring:
    return TaskbarState::Normal;
  case VisualState::Failed:
    return TaskbarState::Error;
  default:
    return TaskbarState::None;
  }
}

int FileTransferIndicator::progress() const
{
  return m_progress;
}

bool FileTransferIndicator::animationRunning() const
{
  return m_timer.isActive();
}

QIcon FileTransferIndicator::icon() const
{
  return m_icon;
}

QString FileTransferIndicator::toolTip() const
{
  return m_toolTip;
}

QPixmap FileTransferIndicator::renderPixmap(int logicalSize, qreal devicePixelRatio) const
{
  if (logicalSize <= 0 || devicePixelRatio <= 0 || !std::isfinite(devicePixelRatio))
    return {};
  const auto physicalSize = qRound(logicalSize * devicePixelRatio);
  QPixmap result(physicalSize, physicalSize);
  result.setDevicePixelRatio(devicePixelRatio);
  result.fill(Qt::transparent);
  QPainter painter(&result);
  painter.setRenderHint(QPainter::Antialiasing);
  if (m_state == VisualState::Idle) {
    m_baseIcon.paint(&painter, QRect(0, 0, logicalSize, logicalSize));
    return result;
  }

  const qreal size = logicalSize;
  if (m_state == VisualState::Ready || m_state == VisualState::Completed || m_state == VisualState::Failed) {
    m_baseIcon.paint(&painter, QRect(0, 0, logicalSize, logicalSize));
    paintBadge(painter, QRectF(size * 0.53, size * 0.53, size * 0.44, size * 0.44), m_state == VisualState::Failed);
    return result;
  }

  const qreal stroke = std::max(1.8, size * 0.10);
  const qreal outline = std::max(0.85, size * 0.025);
  const qreal margin = size * 0.15;
  const QRectF ring(margin, margin, size - 2 * margin, size - 2 * margin);
  painter.setBrush(Qt::NoBrush);
  painter.setPen(QPen(QColor(112, 125, 140, 65), stroke, Qt::SolidLine, Qt::RoundCap));
  painter.drawEllipse(ring);

  // Elapsed time keeps the motion steady even when the GUI skips a timer tick.
  const qreal phase = m_animationClock.isValid() ? (m_animationClock.elapsed() % 1100) / 1100.0 : 0;
  const auto arc = [&](qreal start, qreal span, const QColor &color, qreal width) {
    painter.setPen(QPen(color, width, Qt::SolidLine, Qt::RoundCap));
    painter.drawArc(ring, qRound((90 - start) * 16), -qRound(span * 16));
  };
  const auto silverArc = [&](qreal start, qreal span) {
    // A graphite edge keeps silver readable on light and dark taskbars.
    arc(start, span, QColor(52, 62, 74, 220), stroke + outline);
    arc(start, span, QColor(192, 204, 218), stroke);
  };
  // One centered spinner replaces the asymmetric pointer while busy. Actual
  // progress remains available in the tooltip, window, and native taskbar.
  const qreal start = phase * 360;
  silverArc(start, 110);
  arc(start + 75, 35, QColor(250, 252, 255), stroke * 0.7);
  return result;
}

void FileTransferIndicator::updateIcon()
{
  if (m_state == VisualState::Idle) {
    m_icon = m_baseIcon;
  } else {
    QIcon icon;
    for (int size : {16, 20, 24, 32, 40, 48, 64})
      icon.addPixmap(renderPixmap(size));
    m_icon = icon;
  }
  Q_EMIT iconChanged(m_icon);
}

void FileTransferIndicator::updateToolTip(bool stateChanged)
{
  QStringList lines;
  if (!m_connectionToolTip.isEmpty())
    lines.append(m_connectionToolTip);
  if (m_state != VisualState::Idle) {
    auto summary = m_summary;
    if (m_state == VisualState::Transferring)
      summary += QStringLiteral(" · %1%").arg(m_progress / 10);
    if (!summary.isEmpty())
      lines.append(summary);
    if (!m_detail.isEmpty())
      lines.append(m_detail);
  }
  auto text = lines.join(QLatin1Char('\n'));
  // Windows notification-area hover text is limited to 128 UTF-16 characters.
  if (text.size() > 127)
    text = text.left(126) + QChar(0x2026);
  // An active and a terminal state may share the same (truncated) text.
  if (!stateChanged && m_toolTip == text)
    return;
  m_toolTip = text;
  Q_EMIT toolTipChanged(m_toolTip);
}

void FileTransferIndicator::updateTaskbar()
{
#ifdef Q_OS_WIN
  const auto window = reinterpret_cast<HWND>(m_windowId);
  if (!m_windowId || !IsWindow(window))
    return;
  if (!m_nativeTaskbar)
    m_nativeTaskbar = std::make_unique<NativeTaskbar>();
  auto *taskbar = m_nativeTaskbar->taskbar;
  if (!taskbar)
    return;

  HRESULT progressResult = S_OK;
  switch (taskbarState()) {
  case TaskbarState::Indeterminate:
    progressResult = taskbar->SetProgressState(window, TBPF_INDETERMINATE);
    break;
  case TaskbarState::Normal:
    progressResult = taskbar->SetProgressState(window, TBPF_NORMAL);
    if (SUCCEEDED(progressResult))
      progressResult = taskbar->SetProgressValue(window, m_progress, 1000);
    break;
  case TaskbarState::Error:
    progressResult = taskbar->SetProgressState(window, TBPF_ERROR);
    break;
  case TaskbarState::None:
    progressResult = taskbar->SetProgressState(window, TBPF_NOPROGRESS);
    break;
  }

  HICON overlay = nullptr;
  if (m_state == VisualState::Ready || m_state == VisualState::Completed || m_state == VisualState::Failed) {
    const auto dpi = GetDpiForWindow(window);
    const int size = MulDiv(16, dpi ? dpi : 96, 96);
    QImage image(size, size, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    {
      QPainter painter(&image);
      paintBadge(painter, QRectF(1, 1, size - 2, size - 2), m_state == VisualState::Failed);
    }
    overlay = image.toHICON();
  }
  const auto overlayResult = taskbar->SetOverlayIcon(window, overlay, reinterpret_cast<LPCWSTR>(m_summary.utf16()));
  if (overlay)
    DestroyIcon(overlay);
  if (FAILED(progressResult) || FAILED(overlayResult))
    qWarning("could not update file transfer taskbar status");
#endif
}

} // namespace deskflow::gui
