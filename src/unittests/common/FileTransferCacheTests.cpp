/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */
#include "common/FileTransferCache.h"
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>
#include <stdexcept>

#ifdef Q_OS_WIN
#include <Windows.h>
#include <winioctl.h>
#endif

using deskflow::FileTransferCache;
namespace {
bool write(const QString &path, const QByteArray &bytes = QByteArray("test"))
{
  QFile file(path);
  return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

#ifdef Q_OS_WIN
bool junction(const QString &link, const QString &destination)
{
  if (!QDir().mkdir(link))
    return false;
  const auto native = QDir::toNativeSeparators(link);
  const auto target = QStringLiteral("\\??\\") + QDir::toNativeSeparators(destination);
  const auto handle = CreateFileW(
      reinterpret_cast<LPCWSTR>(native.utf16()), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
      FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr
  );
  if (handle == INVALID_HANDLE_VALUE)
    return false;
  struct Buffer
  {
    DWORD tag;
    WORD length;
    WORD reserved;
    WORD substituteOffset;
    WORD substituteLength;
    WORD printOffset;
    WORD printLength;
    wchar_t paths[1024];
  } buffer{};
  if (target.size() > 1000) {
    CloseHandle(handle);
    return false;
  }
  buffer.tag = IO_REPARSE_TAG_MOUNT_POINT;
  buffer.substituteLength = static_cast<WORD>(target.size() * sizeof(wchar_t));
  buffer.printOffset = buffer.substituteLength + sizeof(wchar_t);
  buffer.length = 8 + buffer.substituteLength + 2 * sizeof(wchar_t);
  memcpy(buffer.paths, target.utf16(), buffer.substituteLength);
  DWORD returned = 0;
  const bool result =
      DeviceIoControl(handle, FSCTL_SET_REPARSE_POINT, &buffer, 8 + buffer.length, nullptr, 0, &returned, nullptr);
  CloseHandle(handle);
  return result;
}
#endif
} // namespace

class FileTransferCacheTests : public QObject
{
  Q_OBJECT
private Q_SLOTS:
  void usageCountsOnlyManagedBatchesIncludingPartialFiles()
  {
    QTemporaryDir root;
    const auto batch = FileTransferCache::createBatch(root.path());
    QVERIFY(write(batch + "/files/received.bin", "12345"));
    QVERIFY(write(batch + "/partial.tmp", "123"));
    const auto markerBytes = QFileInfo(batch + "/.deskflow-filecopy-cache-v1").size();
    QCOMPARE(quint64(markerBytes), FileTransferCache::batchMarkerBytes);
    QVERIFY(write(root.filePath("unrelated.bin"), QByteArray(4096, 'x')));
    const auto unmarked = root.filePath("batch-e0323340-d1a5-411b-8c6a-e8f33d17656f");
    QVERIFY(QDir().mkdir(unmarked));
    QVERIFY(write(unmarked + "/unmanaged.bin"));
    const auto usage = FileTransferCache::inspect(root.path());
    QCOMPARE(usage.managedBatches, 1U);
    QCOMPARE(usage.bytes, quint64(markerBytes) + 8);
    QVERIFY(QFileInfo::exists(unmarked + "/unmanaged.bin"));
  }

  void cleanupPreservesLegacyUnrelatedAndClipboardPaths()
  {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto first = FileTransferCache::createBatch(root.path());
    const auto second = FileTransferCache::createBatch(root.path());
    QVERIFY(write(first + "/files/remove.bin"));
    QVERIFY(write(second + "/files/keep.bin"));
    const auto legacy = root.filePath("e0323340-d1a5-411b-8c6a-e8f33d17656f");
    QVERIFY(QDir().mkdir(legacy));
    QVERIFY(write(legacy + "/legacy.bin"));
    QVERIFY(write(root.filePath("personal.txt")));
    QCOMPARE(FileTransferCache::inspect(root.path()).managedBatches, 2);
    const auto result = FileTransferCache::clean(root.path(), {second + "/files/keep.bin"});
    QCOMPARE(result.removedBatches, 1);
    QCOMPARE(result.protectedBatches, 1);
    QVERIFY(result.errors.isEmpty());
    QVERIFY(!QFileInfo::exists(first));
    QVERIFY(QFileInfo::exists(second + "/files/keep.bin"));
    QVERIFY(QFileInfo::exists(legacy + "/legacy.bin"));
    QVERIFY(QFileInfo::exists(root.filePath("personal.txt")));
  }

  void manualCleanupPreservesUnexpectedLayoutAndRemovesFreshManagedBatch()
  {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto unexpected = FileTransferCache::createBatch(root.path());
    const auto fresh = FileTransferCache::createBatch(root.path());
    QVERIFY(write(unexpected + "/personal.txt"));
    QVERIFY(write(unexpected + "/files/received.bin"));
    QVERIFY(write(fresh + "/files/received.bin"));
    const auto result = FileTransferCache::clean(root.path());
    QCOMPARE(result.removedBatches, 1U);
    QCOMPARE(result.protectedBatches, 0U);
    QVERIFY(QFileInfo::exists(unexpected + "/personal.txt"));
    QVERIFY(QFileInfo::exists(unexpected + "/files/received.bin"));
    QVERIFY(!QFileInfo::exists(fresh));
  }

  void cleanupRetriesOnlyAnEmptyMarkedRemainder()
  {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto empty = FileTransferCache::createBatch(root.path());
    const auto unexpected = FileTransferCache::createBatch(root.path());
    QVERIFY(QDir().rmdir(empty + "/files"));
    QVERIFY(QDir().rmdir(unexpected + "/files"));
    QVERIFY(write(unexpected + "/personal.txt"));
    const auto cutoff = QDateTime::currentDateTimeUtc().addDays(-1);
    QCOMPARE(FileTransferCache::cleanBefore(root.path(), cutoff).removedBatches, 0U);
    QCOMPARE(FileTransferCache::clean(root.path(), {empty}).protectedBatches, 1U);
    QCOMPARE(FileTransferCache::clean(root.path()).removedBatches, 1U);
    QVERIFY(!QFileInfo::exists(empty));
    QVERIFY(QFileInfo::exists(unexpected + "/personal.txt"));
  }

  void activeRootCannotBeCleaned()
  {
    QTemporaryDir root;
    const auto lease = FileTransferCache::lock(root.path());
    const auto batch = FileTransferCache::createBatch(root.path());
    QVERIFY(write(batch + "/files/receiving"));
    QVERIFY_EXCEPTION_THROWN(FileTransferCache::clean(root.path()), std::runtime_error);
    QVERIFY_EXCEPTION_THROWN(
        FileTransferCache::cleanBefore(root.path(), QDateTime::currentDateTimeUtc()), std::runtime_error
    );
    QVERIFY(QFileInfo::exists(batch + "/files/receiving"));
  }

  void cleanupBeforeRemovesOnlyOldUnprotectedManagedBatches()
  {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto old = FileTransferCache::createBatch(root.path());
    const auto kept = FileTransferCache::createBatch(root.path());
    const auto forged = FileTransferCache::createBatch(root.path());
    QVERIFY(write(old + "/files/old.bin"));
    QVERIFY(write(kept + "/files/clipboard.bin"));
    QVERIFY(write(forged + "/.deskflow-filecopy-cache-v1", "not a marker"));
    QVERIFY(write(root.filePath("unmanaged.txt")));
    const auto created = QDateTime::currentDateTimeUtc();
    QTRY_VERIFY(QDateTime::currentDateTimeUtc() > created);
    const auto cutoff = QDateTime::currentDateTimeUtc();
    const auto recent = FileTransferCache::createBatch(root.path());
    QVERIFY(write(recent + "/files/new.bin"));
    const auto result = FileTransferCache::cleanBefore(root.path(), cutoff, {kept + "/files/clipboard.bin"});
    QCOMPARE(result.removedBatches, 1U);
    QCOMPARE(result.protectedBatches, 1U);
    QVERIFY(result.errors.isEmpty());
    QVERIFY(!QFileInfo::exists(old));
    QVERIFY(QFileInfo::exists(kept + "/files/clipboard.bin"));
    QVERIFY(QFileInfo::exists(recent + "/files/new.bin"));
    QVERIFY(QFileInfo::exists(forged));
    QVERIFY(QFileInfo::exists(root.filePath("unmanaged.txt")));
    QCOMPARE(FileTransferCache::clean(root.path(), {kept}).removedBatches, 1U);
    QVERIFY(!QFileInfo::exists(recent));
  }

  void cleanupBeforePreservesBatchWithNewerOrEqualPayload()
  {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto batch = FileTransferCache::createBatch(root.path());
    QVERIFY(write(batch + "/files/other.bin"));
    const auto file = batch + "/files/last.bin";
    QVERIFY(write(file));
    const auto created = QDateTime::currentDateTimeUtc();
    QTRY_VERIFY(QDateTime::currentDateTimeUtc() > created);
    QVERIFY(write(file, "modified"));
    const auto boundary = QFileInfo(file).lastModified();
    QVERIFY(boundary.isValid());
    QCOMPARE(FileTransferCache::cleanBefore(root.path(), boundary).removedBatches, 0U);
    QCOMPARE(FileTransferCache::cleanBefore(root.path(), boundary.addMSecs(-1)).removedBatches, 0U);
    QVERIFY(QFileInfo::exists(batch + "/files/other.bin"));
    QVERIFY(QFileInfo::exists(file));
  }

  void cleanupBeforePreservesUnrecognizedLayoutsAndNewMarkers()
  {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto unexpected = FileTransferCache::createBatch(root.path());
    QVERIFY(write(unexpected + "/personal.txt"));
    const auto directoryMarker = FileTransferCache::createBatch(root.path());
    const auto markerPath = QStringLiteral("/.deskflow-filecopy-cache-v1");
    QVERIFY(QFile::remove(directoryMarker + markerPath));
    QVERIFY(QDir().mkdir(directoryMarker + markerPath));
    const auto newer = FileTransferCache::createBatch(root.path());
    const auto created = QDateTime::currentDateTimeUtc();
    QTRY_VERIFY(QDateTime::currentDateTimeUtc() > created);
    const auto cutoff = QDateTime::currentDateTimeUtc();
    QFile marker(newer + markerPath);
    QVERIFY(marker.open(QIODevice::ReadWrite));
    QVERIFY(marker.setFileTime(cutoff.addSecs(60), QFileDevice::FileModificationTime));
    marker.close();
    QCOMPARE(FileTransferCache::cleanBefore(root.path(), cutoff).removedBatches, 0U);
    QVERIFY(QFileInfo::exists(unexpected + "/personal.txt"));
    QVERIFY(QFileInfo(directoryMarker + markerPath).isDir());
    QVERIFY(QFileInfo::exists(newer));
  }

  void cleanupBeforeRejectsBadDatesAndHonorsCancellation()
  {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto batch = FileTransferCache::createBatch(root.path());
    const auto now = QDateTime::currentDateTimeUtc();
    QVERIFY_EXCEPTION_THROWN(FileTransferCache::cleanBefore(root.path(), {}), std::runtime_error);
    QVERIFY_EXCEPTION_THROWN(FileTransferCache::cleanBefore(root.path(), now.addDays(1)), std::runtime_error);
    QVERIFY_EXCEPTION_THROWN(
        FileTransferCache::cleanBefore(root.path(), now, {}, [] { return true; }), std::runtime_error
    );
    QVERIFY(QFileInfo::exists(batch));
  }

  void clipboardAncestorsProtectBatchesWithNativeAndExtendedPaths()
  {
    QTemporaryDir root;
    const auto batch = FileTransferCache::createBatch(root.path());
    QVERIFY(write(batch + "/files/keep.bin"));
    QStringList ancestors{root.path(), QDir::toNativeSeparators(root.path())};
#ifdef Q_OS_WIN
    ancestors.append(QStringLiteral("\\\\?\\") + QDir::toNativeSeparators(root.path()));
    ancestors.append(QDir::toNativeSeparators(root.path().left(3)));
#endif
    for (const auto &ancestor : ancestors) {
      const auto result = FileTransferCache::clean(root.path(), {ancestor});
      QCOMPARE(result.removedBatches, 0);
      QCOMPARE(result.protectedBatches, 1);
      QVERIFY(result.errors.isEmpty());
      QVERIFY(QFileInfo::exists(batch + "/files/keep.bin"));
    }
  }

  void markerAndDirectParentRequired()
  {
    QTemporaryDir root;
    QTemporaryDir outside;
    const auto validElsewhere = FileTransferCache::createBatch(outside.path());
    QVERIFY_EXCEPTION_THROWN(FileTransferCache::removeBatch(root.path(), validElsewhere), std::runtime_error);
    const auto forged = root.filePath("batch-e0323340-d1a5-411b-8c6a-e8f33d17656f");
    QVERIFY(QDir().mkdir(forged));
    QVERIFY(write(forged + "/personal.bin"));
    QVERIFY(write(forged + "/.deskflow-filecopy-cache-v1", "invalid marker"));
    QCOMPARE(FileTransferCache::clean(root.path()).removedBatches, 0);
    QVERIFY(QFileInfo::exists(forged + "/personal.bin"));
  }

  void unsafePathsRejected()
  {
    QVERIFY_EXCEPTION_THROWN(FileTransferCache::validatedRoot("relative/cache"), std::runtime_error);
    QVERIFY_EXCEPTION_THROWN(FileTransferCache::validatedRoot(QDir::rootPath()), std::runtime_error);
    QTemporaryDir root;
    QVERIFY_EXCEPTION_THROWN(FileTransferCache::validatedRoot(root.path() + "/../other"), std::runtime_error);
#ifdef Q_OS_WIN
    QVERIFY_EXCEPTION_THROWN(FileTransferCache::validatedRoot("\\\\server\\share\\cache"), std::runtime_error);
    QVERIFY_EXCEPTION_THROWN(FileTransferCache::validatedRoot("C:/cache:stream"), std::runtime_error);
#endif
  }

  void unavailableDriveIsRejected()
  {
#ifdef Q_OS_WIN
    const auto drives = GetLogicalDrives();
    QVERIFY(drives != 0);
    for (int index = 25; index >= 0; --index) {
      if (drives & (DWORD(1) << index))
        continue;
      const auto path = QString(QChar('A' + index)) + QStringLiteral(":/DeskflowCacheTest");
      QVERIFY_EXCEPTION_THROWN(FileTransferCache::validatedRoot(path), std::runtime_error);
      return;
    }
    QSKIP("No unused drive letter is available");
#else
    QSKIP("Windows drive validation test");
#endif
  }

  void mappedNetworkDriveIsRejected()
  {
#ifdef Q_OS_WIN
    const auto path = qEnvironmentVariable("DESKFLOW_TEST_REMOTE_CACHE");
    if (path.isEmpty())
      QSKIP("Set DESKFLOW_TEST_REMOTE_CACHE to an existing mapped network drive folder");
    const auto drive = QDir::toNativeSeparators(path.left(3));
    QCOMPARE(GetDriveTypeW(reinterpret_cast<LPCWSTR>(drive.utf16())), UINT(DRIVE_REMOTE));
    QVERIFY_EXCEPTION_THROWN(FileTransferCache::validatedRoot(path), std::runtime_error);
    QVERIFY_EXCEPTION_THROWN(FileTransferCache::clean(path), std::runtime_error);
#else
    QSKIP("Windows mapped network drive validation test");
#endif
  }

  void cancellationPreservesFiles()
  {
    QTemporaryDir root;
    const auto batch = FileTransferCache::createBatch(root.path());
    QVERIFY(write(batch + "/files/keep.bin"));
    QVERIFY_EXCEPTION_THROWN(FileTransferCache::inspect(root.path(), [] { return true; }), std::runtime_error);
    QVERIFY_EXCEPTION_THROWN(
        FileTransferCache::removeBatch(root.path(), batch, [] { return true; }), std::runtime_error
    );
    QVERIFY(QFileInfo::exists(batch + "/files/keep.bin"));
  }

  void quotaAndLowDiskSpaceAreIndependent()
  {
    constexpr auto gib = FileTransferCache::gibibyte;
    FileTransferCache::requireCapacity(gib, gib, 2 * gib, 3 * gib);
    QVERIFY_EXCEPTION_THROWN(FileTransferCache::requireCapacity(gib, gib + 1, 2 * gib, 4 * gib), std::runtime_error);
    QVERIFY_EXCEPTION_THROWN(FileTransferCache::requireCapacity(3 * gib, 0, 2 * gib, 4 * gib), std::runtime_error);
    QVERIFY_EXCEPTION_THROWN(FileTransferCache::requireCapacity(0, gib, 20 * gib, gib), std::runtime_error);
    QVERIFY_EXCEPTION_THROWN(FileTransferCache::requireCapacity(0, 0, 20 * gib, -1), std::runtime_error);
  }

  void junctionInsideManagedBatchNeverDeletesOutsideFiles()
  {
#ifdef Q_OS_WIN
    QTemporaryDir root;
    QTemporaryDir outside;
    const auto batch = FileTransferCache::createBatch(root.path());
    QVERIFY(write(outside.filePath("keep.bin")));
    const auto link = batch + "/files/junction";
    QVERIFY2(junction(link, outside.path()), "NTFS junction creation failed");
    const auto created = QDateTime::currentDateTimeUtc();
    QTRY_VERIFY(QDateTime::currentDateTimeUtc() > created);
    const auto timed = FileTransferCache::cleanBefore(root.path(), QDateTime::currentDateTimeUtc());
    QCOMPARE(timed.removedBatches, 0U);
    QCOMPARE(timed.errors.size(), 1);
    QVERIFY(QFileInfo::exists(outside.filePath("keep.bin")));
    const auto result = FileTransferCache::clean(root.path());
    QCOMPARE(result.removedBatches, 0);
    QCOMPARE(result.errors.size(), 1);
    QVERIFY(result.errors.front().contains("reparse"));
    QVERIFY(QFileInfo::exists(outside.filePath("keep.bin")));
    QVERIFY_EXCEPTION_THROWN(FileTransferCache::validatedRoot(link), std::runtime_error);
    QVERIFY(QDir().rmdir(link));
#else
    QSKIP("Windows junction protection test");
#endif
  }

  void lockedCachedFileReportsFailureAndCanBeRetried()
  {
#ifdef Q_OS_WIN
    QTemporaryDir root;
    const auto batch = FileTransferCache::createBatch(root.path());
    const auto file = batch + "/files/locked.bin";
    const auto sibling = batch + "/files/another.bin";
    QVERIFY(write(sibling));
    QVERIFY(write(file));
    const auto created = QDateTime::currentDateTimeUtc();
    QTRY_VERIFY(QDateTime::currentDateTimeUtc() > created);
    const auto native = QDir::toNativeSeparators(file);
    const auto handle = CreateFileW(
        reinterpret_cast<LPCWSTR>(native.utf16()), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr
    );
    QVERIFY(handle != INVALID_HANDLE_VALUE);
    const auto timed = FileTransferCache::cleanBefore(root.path(), QDateTime::currentDateTimeUtc());
    const auto siblingPreserved = QFileInfo::exists(sibling);
    const auto result = FileTransferCache::clean(root.path());
    CloseHandle(handle);
    QCOMPARE(timed.removedBatches, 0U);
    QCOMPARE(timed.errors.size(), 1);
    QVERIFY(siblingPreserved);
    QCOMPARE(result.removedBatches, 0);
    QCOMPARE(result.errors.size(), 1);
    QVERIFY(QFileInfo::exists(file));
    QVERIFY(QFileInfo::exists(sibling));
    QCOMPARE(FileTransferCache::clean(root.path()).removedBatches, 1);
#else
    QSKIP("Windows file sharing test");
#endif
  }
};

QTEST_GUILESS_MAIN(FileTransferCacheTests)
#include "FileTransferCacheTests.moc"
