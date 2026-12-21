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
  // Windows can emit Trigger as part of a double-click. Ignore it even
  // when a transfer failed so a single click never acknowledges the error.
  if (deskflow::platform::isWindows())
    return reason == QSystemTrayIcon::DoubleClick ? TrayAction::Show : TrayAction::Ignore;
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
