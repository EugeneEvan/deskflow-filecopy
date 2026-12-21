/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2024 Chris Rizzitello <sithlord48@gmail.com>
 * SPDX-FileCopyrightText: (C) 2012 - 2016 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2008 Volker Lanz <vl@fidra.de>
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "AboutDialog.h"
#include "ui_AboutDialog.h"

#include "common/Constants.h"
#include "common/Settings.h"
#include "common/VersionInfo.h"

#include <QClipboard>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QRegularExpression>

namespace {
QString productLabel()
{
  const auto product = QStringLiteral("Deskflow FileCopy");
  QFile marker(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("deskflow-filecopy.package")));
  if (!marker.open(QIODevice::ReadOnly) || marker.readLine(64).trimmed() != "Deskflow FileCopy")
    return product;
  const auto version = QString::fromUtf8(marker.readLine(64)).trimmed();
  static const QRegularExpression packageVersion(QStringLiteral(R"(^\d+\.\d+\.\d+(?:[.-][A-Za-z0-9.-]+)?$)"));
  return packageVersion.match(version).hasMatch() ? product + ' ' + version : product;
}
} // namespace

AboutDialog::AboutDialog(QWidget *parent) : QDialog(parent), ui{std::make_unique<Ui::AboutDialog>()}
{
  ui->setupUi(this);

  const int px = (fontMetrics().height() * 6);
  const QSize pixmapSize(px, px);
  ui->lblIcon->setFixedSize(pixmapSize);

  ui->lblIcon->setPixmap(QPixmap(QIcon::fromTheme(kRevFqdnName).pixmap(QSize().scaled(pixmapSize, Qt::KeepAspectRatio)))
  );

  ui->btnCopyVersion->setIcon(QIcon::fromTheme(QIcon::ThemeIcon::EditCopy));
  connect(ui->btnCopyVersion, &QPushButton::clicked, this, &AboutDialog::copyVersionText);

  ui->lblVersion->setText(kDisplayVersion);
  updateText();
  ui->lblCopyright->setText(
      QString::fromUtf8(kCopyright).replace(QStringLiteral("Copyright (C)"), QStringLiteral("©"))
  );

  // Use non-breaking space in each awesome dev name so names are not split across lines.
  QStringList devsNbsp;
  for (const auto &dev : s_awesomeDevs) {
    QString withNbsp = dev;
    devsNbsp.append(withNbsp.replace(" ", QStringLiteral("&nbsp;")));
  }

  ui->lblImportantDevs->setTextFormat(Qt::RichText);
  ui->lblImportantDevs->setText(QStringLiteral("%1\n").arg(devsNbsp.join(", ")));

  ui->btnOk->setDefault(true);
  connect(ui->btnOk, &QPushButton::clicked, this, &AboutDialog::close);
}

void AboutDialog::changeEvent(QEvent *event)
{
  QDialog::changeEvent(event);
  if (event->type() == QEvent::LanguageChange) {
    ui->retranslateUi(this);
    updateText();
  }
}

void AboutDialog::updateText()
{
  setWindowTitle(tr("About Deskflow FileCopy"));
  ui->lblDescription->setText(QStringLiteral("%1\n%2\n%3")
                                  .arg(
                                      productLabel(), tr("Windows file copy, based on Deskflow"),
                                      tr("Independent derivative maintained by EugeneEvan")
                                  ));
}

void AboutDialog::copyVersionText() const
{
  QString infoString = QStringLiteral("%1\n%2: %3 (%4)\nQt: %5\n%6")
                           .arg(
                               productLabel(), kAppName, kVersion, kVersionGitSha, qVersion(),
                               tr("System: %1").arg(QSysInfo::prettyProductName())
                           );
  if (Settings::isPortableMode()) {
    infoString.append(QStringLiteral("\n") + tr("Portable Mode"));
  }
#ifdef Q_OS_LINUX
  infoString.append(
      QStringLiteral("\n") +
      tr("Session: %1 (%2)").arg(qEnvironmentVariable("XDG_CURRENT_DESKTOP"), qEnvironmentVariable("XDG_SESSION_TYPE"))
  );
#endif
  QGuiApplication::clipboard()->setText(infoString);
}

AboutDialog::~AboutDialog() = default;
