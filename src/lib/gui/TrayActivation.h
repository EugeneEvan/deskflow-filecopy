/*
 * SPDX-FileCopyrightText: (C) 2026 Deskflow FileCopy contributors
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QGuiApplication>
#include <QSystemTrayIcon>
#include <QWidget>

#include "common/PlatformInfo.h"

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace deskflow::gui {

enum class TrayAction
{
  Ignore,
  Show,
  Hide
};

inline TrayAction trayAction(QSystemTrayIcon::ActivationReason reason, bool visible, bool failed)
{
  // One Windows double-click may also emit Trigger. Both events must bring
  // the window forward, even if it is minimized or behind another window.
  if (deskflow::platform::isWindows() && (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick))
    return TrayAction::Show;
  if (reason != QSystemTrayIcon::Trigger)
    return TrayAction::Ignore;
  return visible && !failed ? TrayAction::Hide : TrayAction::Show;
}

inline void showAndActivateWindow(QWidget &window)
{
  window.showNormal();
#ifdef Q_OS_WIN
  // A launcher using SW_HIDE can override the first native ShowWindow.
  // Qt still considers the widget visible and may skip later show requests.
  if (QGuiApplication::platformName() == "windows") {
    const auto handle = reinterpret_cast<HWND>(window.winId());
    if (!IsWindowVisible(handle) || IsIconic(handle))
      ShowWindow(handle, SW_RESTORE);
  }
#endif
  window.raise();
  window.activateWindow();
}

} // namespace deskflow::gui
