/*
 * SPDX-FileCopyrightText: (C) 2026 Deskflow FileCopy contributors
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "FileTransferIndicatorTests.h"
#include "gui/FileTransferIndicator.h"
#include "gui/TrayActivation.h"

#include <QApplication>
#include <QLabel>
#include <QScreen>
#include <QPainter>
#include <QSignalSpy>
#include <QWidget>

using deskflow::gui::FileTransferIndicator;
using deskflow::gui::FileTransferProgressModel;
using State = FileTransferIndicator::VisualState;
using TaskbarState = FileTransferIndicator::TaskbarState;

namespace {
void apply(FileTransferIndicator &indicator, const QString &state, quint64 done = 0, quint64 total = 10000)
{
  FileTransferProgressModel model;
  const QJsonObject json{{"id", "a"}, {"state", state}, {"received", qint64(done)}, {"total", qint64(total)}};
  QVERIFY(model.update(json, 0));
  indicator.apply(model.status(), model.metrics(0), QStringLiteral("Shared status"), QStringLiteral("Shared detail"));
}

QIcon baseIcon()
{
  QPixmap pixmap(32, 32);
  pixmap.fill(Qt::transparent);
  QPainter painter(&pixmap);
  painter.fillRect(QRect(8, 8, 12, 12), QColor(40, 90, 140));
  return QIcon(pixmap);
}
} // namespace

void FileTransferIndicatorTests::trayClicksRestoreWindow()
{
  using deskflow::gui::trayAction;
  using deskflow::gui::TrayAction;
  using Tray = QSystemTrayIcon;
  for (const auto reason : {Tray::Context, Tray::MiddleClick, Tray::Unknown}) {
    QCOMPARE(trayAction(reason, true, true), TrayAction::Ignore);
    QCOMPARE(trayAction(reason, false, false), TrayAction::Ignore);
  }
#ifdef Q_OS_WIN
  for (const bool visible : {false, true}) {
    for (const bool failed : {false, true}) {
      QCOMPARE(trayAction(Tray::Trigger, visible, failed), TrayAction::Ignore);
      QCOMPARE(trayAction(Tray::DoubleClick, visible, failed), TrayAction::Show);
    }
  }
  QWidget window;
  auto click = [&](Tray::ActivationReason reason) {
    if (trayAction(reason, window.isVisible(), false) == TrayAction::Show)
      deskflow::gui::showAndActivateWindow(window);
  };
  click(Tray::Trigger);
  QVERIFY(!window.isVisible());
  click(Tray::DoubleClick);
  click(Tray::Trigger);
  QVERIFY(window.isVisible());
  QVERIFY(!window.isMinimized());
  window.showMinimized();
  click(Tray::Trigger);
  QVERIFY(window.isMinimized());
  click(Tray::DoubleClick);
  QVERIFY(!window.isMinimized());
#else
  QCOMPARE(trayAction(Tray::Trigger, true, true), TrayAction::Show);
  QCOMPARE(trayAction(Tray::Trigger, true, false), TrayAction::Hide);
  QCOMPARE(trayAction(Tray::DoubleClick, false, false), TrayAction::Ignore);
#endif
}

void FileTransferIndicatorTests::hiddenNativeWindowRestoresOnFirstClick()
{
#ifdef Q_OS_WIN
  if (QGuiApplication::platformName() != "windows")
    QSKIP("Native Windows desktop required");
  QWidget window;
  window.resize(64, 64);
  window.setWindowTitle(QStringLiteral("Deskflow test"));
  const auto handle = reinterpret_cast<HWND>(window.winId());
  deskflow::gui::showAndActivateWindow(window);
  QVERIFY(window.isVisible());
  QVERIFY(IsWindowVisible(handle));
  ShowWindow(handle, SW_HIDE);
  QVERIFY(!IsWindowVisible(handle));
  deskflow::gui::showAndActivateWindow(window);
  QVERIFY(IsWindowVisible(handle));
  ShowWindow(handle, SW_MINIMIZE);
  deskflow::gui::showAndActivateWindow(window);
  QVERIFY(IsWindowVisible(handle));
  QVERIFY(!IsIconic(handle));
#else
  QSKIP("Native Windows desktop required");
#endif
}

void FileTransferIndicatorTests::preparingAndVerifyingDoNotClaimPercentage()
{
  FileTransferIndicator indicator;
  apply(indicator, "preparing");
  QCOMPARE(indicator.visualState(), State::Preparing);
  QCOMPARE(indicator.taskbarState(), TaskbarState::Indeterminate);
  QCOMPARE(indicator.progress(), 0);
  QVERIFY(indicator.animationRunning());
  apply(indicator, "receiving", 10000);
  QCOMPARE(indicator.visualState(), State::Verifying);
  QCOMPARE(indicator.taskbarState(), TaskbarState::Indeterminate);
  QCOMPARE(indicator.progress(), 0);
  QVERIFY(indicator.animationRunning());
  apply(indicator, "sending", 0, 0);
  QCOMPARE(indicator.taskbarState(), TaskbarState::Indeterminate);
  QVERIFY(indicator.animationRunning());
}

void FileTransferIndicatorTests::transferUsesRealProgressAndClampsBeforeSuccess()
{
  FileTransferIndicator indicator;
  apply(indicator, "sending", 2500);
  QCOMPARE(indicator.visualState(), State::Transferring);
  QCOMPARE(indicator.taskbarState(), TaskbarState::Normal);
  QCOMPARE(indicator.progress(), 250);
  FileTransferProgressModel::Status status;
  status.id = "a";
  status.state = "receiving";
  status.bytesDone = 9000;
  status.bytesTotal = 10000;
  FileTransferProgressModel::Metrics metrics;
  metrics.progress = 1000;
  indicator.apply(status, metrics, {}, {});
  QCOMPARE(indicator.progress(), 999);
  apply(indicator, "ready", 10000);
  QCOMPARE(indicator.visualState(), State::Ready);
  QCOMPARE(indicator.progress(), 1000);
  QCOMPARE(indicator.taskbarState(), TaskbarState::None);
}

void FileTransferIndicatorTests::onlyActiveStatesAnimate()
{
  FileTransferIndicator indicator;
  QVERIFY(!indicator.animationRunning());
  apply(indicator, "receiving", 1000);
  QSignalSpy icons(&indicator, &FileTransferIndicator::iconChanged);
  QTRY_VERIFY_WITH_TIMEOUT(icons.count() > 0, 500);
  for (const auto &state : {"ready", "completed", "failed", "cancelled"}) {
    apply(indicator, state, 10000);
    QVERIFY(!indicator.animationRunning());
    icons.clear();
    QTest::qWait(120);
    QCOMPARE(icons.count(), 0);
  }
}

void FileTransferIndicatorTests::zeroProgressStillShowsActivityWithoutAdvancingProgress()
{
  FileTransferIndicator indicator;
  indicator.setBaseIcon(baseIcon());
  apply(indicator, "sending", 0);
  const auto first = indicator.renderPixmap(24).toImage();
  QTest::qWait(240);
  QVERIFY(indicator.renderPixmap(24).toImage() != first);
  QCOMPARE(indicator.progress(), 0);
  QVERIFY(indicator.toolTip().contains("0%"));
}

void FileTransferIndicatorTests::failureWaitsForAcknowledgementAndRetryRecovers()
{
  FileTransferIndicator indicator;
  apply(indicator, "failed", 3000);
  QCOMPARE(indicator.visualState(), State::Failed);
  QCOMPARE(indicator.taskbarState(), TaskbarState::Error);
  indicator.clipboardChanged();
  QCOMPARE(indicator.visualState(), State::Failed);
  indicator.acknowledgeFailure();
  QCOMPARE(indicator.visualState(), State::Idle);
  apply(indicator, "failed", 3000);
  QCOMPARE(indicator.visualState(), State::Idle);
  apply(indicator, "sending", 1000);
  QCOMPARE(indicator.visualState(), State::Transferring);
  QVERIFY(indicator.animationRunning());
  apply(indicator, "failed", 2000);
  QCOMPARE(indicator.visualState(), State::Failed);
  QVERIFY(!indicator.animationRunning());
}

void FileTransferIndicatorTests::clipboardChangeClearsSuccessWithoutResurrectingIt()
{
  FileTransferIndicator indicator;
  for (const auto &state : {"ready", "completed"}) {
    apply(indicator, "receiving", 1000);
    apply(indicator, state, 10000);
    indicator.clipboardChanged();
    QCOMPARE(indicator.visualState(), State::Idle);
    apply(indicator, state, 10000);
    QCOMPARE(indicator.visualState(), State::Idle);
  }
  apply(indicator, "receiving", 1000);
  indicator.clipboardChanged();
  QCOMPARE(indicator.visualState(), State::Transferring);
}

void FileTransferIndicatorTests::disconnectInvalidatesOldStatus()
{
  FileTransferIndicator indicator;
  apply(indicator, "receiving", 1000);
  indicator.setConnected(false);
  QCOMPARE(indicator.visualState(), State::Idle);
  QVERIFY(!indicator.animationRunning());
  apply(indicator, "ready", 10000);
  QCOMPARE(indicator.visualState(), State::Idle);
  indicator.setConnected(true);
  apply(indicator, "receiving", 1000);
  QCOMPARE(indicator.visualState(), State::Idle);
  apply(indicator, "preparing");
  QCOMPARE(indicator.visualState(), State::Preparing);
  indicator.invalidate();
  QCOMPARE(indicator.visualState(), State::Idle);
  QVERIFY(!indicator.animationRunning());
}

void FileTransferIndicatorTests::cancelledAndIdleRestoreBaseIcon()
{
  FileTransferIndicator indicator;
  const auto base = baseIcon();
  indicator.setBaseIcon(base);
  apply(indicator, "receiving", 2000);
  apply(indicator, "cancelled", 2000);
  QCOMPARE(indicator.visualState(), State::Idle);
  QCOMPARE(indicator.taskbarState(), TaskbarState::None);
  QCOMPARE(indicator.icon().cacheKey(), base.cacheKey());
  apply(indicator, "receiving", 1000);
  indicator.clear();
  QCOMPARE(indicator.icon().cacheKey(), base.cacheKey());
  QVERIFY(!indicator.animationRunning());
}

void FileTransferIndicatorTests::disconnectedFailureRemainsUntilAcknowledged()
{
  FileTransferIndicator indicator;
  apply(indicator, "receiving", 1000);
  apply(indicator, "failed", 1000);
  indicator.setConnected(false);
  QCOMPARE(indicator.visualState(), State::Failed);
  QCOMPARE(indicator.taskbarState(), TaskbarState::Error);
  QVERIFY(!indicator.animationRunning());
  apply(indicator, "receiving", 1000);
  QCOMPARE(indicator.visualState(), State::Failed);
  indicator.acknowledgeFailure();
  QCOMPARE(indicator.visualState(), State::Idle);
  indicator.setConnected(true);
  apply(indicator, "failed", 1000);
  QCOMPARE(indicator.visualState(), State::Idle);
}

void FileTransferIndicatorTests::hoverTextUsesSharedPresentationWithoutAnimationUpdates()
{
  FileTransferIndicator indicator;
  indicator.setConnectionToolTip("Deskflow FileCopy\nConnected");
  QCOMPARE(indicator.toolTip(), QStringLiteral("Deskflow FileCopy\nConnected"));
  apply(indicator, "sending", 2500);
  QVERIFY(indicator.toolTip().contains("Shared status"));
  QVERIFY(indicator.toolTip().contains("Shared detail"));
  QVERIFY(indicator.toolTip().contains("25%"));
  QSignalSpy toolTips(&indicator, &FileTransferIndicator::toolTipChanged);
  QTest::qWait(180);
  QCOMPARE(toolTips.count(), 0);
  apply(indicator, "receiving", 10000);
  QVERIFY(!indicator.toolTip().contains('%'));
  indicator.clear();
  QCOMPARE(indicator.toolTip(), QStringLiteral("Deskflow FileCopy\nConnected"));
}

#ifdef Q_OS_WIN
void FileTransferIndicatorTests::stationaryTrayHoverTracksProgressAndCompletion()
{
  QSystemTrayIcon tray;
  FileTransferIndicator indicator;
  int samples = 0;
  bool hovering = true;
  const auto screen = QGuiApplication::primaryScreen()->geometry();
  const QRect icon(screen.bottomRight() - QPoint(24, 24), QSize(20, 20));
  indicator.bindTrayIcon(tray, [&] {
    ++samples;
    return hovering ? icon : QRect();
  });
  const auto visibleTip = []() -> QLabel * {
    for (auto *widget : QApplication::topLevelWidgets()) {
      if (widget->isVisible() && widget->windowType() == Qt::ToolTip)
        return qobject_cast<QLabel *>(widget);
    }
    return nullptr;
  };

  indicator.setConnectionToolTip("Deskflow FileCopy\nConnected");
  QCOMPARE(tray.toolTip(), indicator.toolTip());
  QCOMPARE(samples, 0);
  apply(indicator, "sending", 2500);
  QTRY_VERIFY_WITH_TIMEOUT(visibleTip(), 1000);
  auto *tip = visibleTip();
  QVERIFY(tip->text().contains("25%"));
  QVERIFY(tray.toolTip().isEmpty());
  QVERIFY(tip->windowFlags().testFlag(Qt::WindowDoesNotAcceptFocus));
  QVERIFY(tip->windowFlags().testFlag(Qt::WindowTransparentForInput));
  QVERIFY2(screen.contains(tip->geometry()), qPrintable(QDebug::toString(tip->geometry())));
  QVERIFY(!tip->geometry().intersects(icon));
  if (QGuiApplication::platformName() == "windows") {
    const auto handle = reinterpret_cast<HWND>(tip->winId());
    QVERIFY(IsWindowVisible(handle));
    QVERIFY(GetForegroundWindow() != handle);
  }
  apply(indicator, "sending", 7800);
  QCOMPARE(visibleTip(), tip);
  QVERIFY(tip->text().contains("78%"));
  QVERIFY(!tip->text().contains("25%"));
  apply(indicator, "sending", 10000);
  QCOMPARE(visibleTip(), tip);
  QVERIFY(!tip->text().contains('%'));
  apply(indicator, "completed", 10000);
  QCOMPARE(visibleTip(), tip);
  QCOMPARE(tip->text(), indicator.toolTip());
  QVERIFY(!tip->text().contains("78%"));
  hovering = false;
  QTRY_VERIFY_WITH_TIMEOUT(!visibleTip(), 500);
  QCOMPARE(tray.toolTip(), indicator.toolTip());
  const auto idleSamples = samples;
  QTest::qWait(240);
  QCOMPARE(samples, idleSamples);

  hovering = true;
  apply(indicator, "receiving", 3100);
  QTRY_VERIFY_WITH_TIMEOUT(visibleTip(), 1000);
  QVERIFY(visibleTip()->text().contains("31%"));
  tray.activated(QSystemTrayIcon::Context);
  QVERIFY(!visibleTip());
  hovering = false;
  const auto previous = samples;
  QTRY_VERIFY_WITH_TIMEOUT(samples > previous, 500);
  QCOMPARE(tray.toolTip(), indicator.toolTip());
  hovering = true;
  QTRY_VERIFY_WITH_TIMEOUT(visibleTip(), 1000);
  apply(indicator, "failed");
  QVERIFY(visibleTip());
  QCOMPARE(visibleTip()->text(), indicator.toolTip());
  QVERIFY(!visibleTip()->text().contains("31%"));
  indicator.acknowledgeFailure();
  QVERIFY(!visibleTip());
  QCOMPARE(tray.toolTip(), QStringLiteral("Deskflow FileCopy\nConnected"));
  apply(indicator, "receiving", 9000);
  QTRY_VERIFY_WITH_TIMEOUT(visibleTip(), 1000);
  apply(indicator, "ready", 10000);
  QVERIFY(visibleTip());
  QCOMPARE(visibleTip()->text(), indicator.toolTip());
  indicator.clipboardChanged();
  QVERIFY(!visibleTip());
}
#endif

void FileTransferIndicatorTests::rendersCenteredSpinnerAtTraySizes()
{
  FileTransferIndicator indicator;
  indicator.setBaseIcon(baseIcon());
  apply(indicator, "receiving", 2500);
  for (int size : {16, 20, 24, 32}) {
    for (qreal ratio : {1.0, 1.25, 1.5, 2.0}) {
      const auto rendered = indicator.renderPixmap(size, ratio);
      QCOMPARE(rendered.size(), QSize(qRound(size * ratio), qRound(size * ratio)));
      QCOMPARE(rendered.devicePixelRatio(), ratio);
      const auto image = rendered.toImage();
      QCOMPARE(image.pixelColor(image.width() / 2, image.height() / 2).alpha(), 0);
    }
  }
}

void FileTransferIndicatorTests::terminalBadgesHaveDistinctColors()
{
  FileTransferIndicator indicator;
  indicator.setBaseIcon(baseIcon());
  for (const auto &state : {"ready", "completed", "failed"}) {
    apply(indicator, state, 10000);
    const auto image = indicator.renderPixmap(32).toImage();
    int coloredPixels = 0;
    for (int y = 0; y < image.height(); ++y) {
      for (int x = 0; x < image.width(); ++x) {
        const auto color = image.pixelColor(x, y);
        const bool matches =
            QString(state) == "failed" ? color.red() > color.green() * 1.5 : color.green() > color.red() * 1.5;
        if (color.alpha() > 128 && matches)
          ++coloredPixels;
      }
    }
    QVERIFY(coloredPixels > 12);
  }
}

QTEST_MAIN(FileTransferIndicatorTests)
