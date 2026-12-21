/*
 * SPDX-FileCopyrightText: (C) 2026 Deskflow FileCopy contributors
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QSystemTrayIcon>

#include "common/PlatformInfo.h"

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

} // namespace deskflow::gui
