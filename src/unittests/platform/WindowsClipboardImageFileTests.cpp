/*
 * SPDX-FileCopyrightText: (C) 2026 Deskflow FileCopy contributors
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */
#include "WindowsClipboardImageFileTests.h"
#include "base/ILogOutputter.h"
#include "common/FileTransferCache.h"
#include "deskflow/FileTransferFormat.h"
#include "platform/MSWindowsClipboard.h"
#include "platform/MSWindowsClipboardFileConverter.h"
#include "platform/WindowsClipboardImageFile.h"
#include <QElapsedTimer>
#include <QImage>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <atomic>
#include <cstring>
#include <memory>

namespace {
bool isolatedNativeClipboard()
{
  if (qEnvironmentVariableIntValue("DESKFLOW_TEST_NATIVE_CLIPBOARD") != 1)
    return false;
  wchar_t name[256]{};
  DWORD size = 0;
  return GetUserObjectInformationW(GetProcessWindowStation(), UOI_NAME, name, sizeof(name), &size) && name[0] &&
         _wcsicmp(name, L"WinSta0") != 0;
}

std::string imageDib(int depth, bool alpha, bool topDown)
{
  BITMAPINFOHEADER header{};
  header.biSize = sizeof(header);
  header.biWidth = 2;
  header.biHeight = topDown ? -2 : 2;
  header.biPlanes = 1;
  header.biBitCount = WORD(depth);
  header.biCompression = BI_RGB;
  const unsigned char top24[] = {0, 0, 255, 0, 255, 0, 0, 0};
  const unsigned char bottom24[] = {255, 0, 0, 255, 255, 255, 0, 0};
  const unsigned char top32[] = {0, 0, 255, 127, 0, 255, 0, 255};
  const unsigned char bottom32[] = {255, 0, 0, 17, 255, 255, 255, 255};
  const auto *top = depth == 24 ? top24 : top32;
  const auto *bottom = depth == 24 ? bottom24 : bottom32;
  std::string dib(reinterpret_cast<const char *>(&header), sizeof(header));
  dib.append(reinterpret_cast<const char *>(topDown ? top : bottom), 8);
  dib.append(reinterpret_cast<const char *>(topDown ? bottom : top), 8);
  if (depth == 32 && !alpha)
    for (size_t i = sizeof(header) + 3; i < dib.size(); i += 4)
      dib[i] = 0;
  return dib;
}

struct NativeClipboard
{
  HWND window = CreateWindowExW(
      0, L"STATIC", L"Deskflow Image Test", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr
  );
  ~NativeClipboard()
  {
    if (window)
      DestroyWindow(window);
  }
  quint32 publishFiles(const std::string &files)
  {
    MSWindowsClipboard clipboard(window);
    if (!window || !clipboard.open(0))
      return 0;
    bool ok = clipboard.emptyUnowned();
    if (ok) {
      clipboard.add(IClipboard::Format::Files, files);
      ok = clipboard.has(IClipboard::Format::Files);
    }
    clipboard.close();
    return ok ? GetClipboardSequenceNumber() : 0;
  }
  quint32 publish(const std::string &dib)
  {
    MSWindowsClipboard clipboard(window);
    if (!window || !clipboard.open(0))
      return 0;
    bool ok = clipboard.empty();
    if (ok) {
      clipboard.add(IClipboard::Format::Bitmap, dib);
      clipboard.add(IClipboard::Format::Text, "Deskflow image file test");
      clipboard.add(IClipboard::Format::HTML, "<b>Deskflow image file test</b>");
      ok = clipboard.bitmapWriteSucceeded();
    }
    clipboard.close();
    return ok ? GetClipboardSequenceNumber() : 0;
  }
};

// Observe the existing conversion log before GDI/pixel conversion starts.
// This outputter uses only Win32 calls: logging from a log outputter would
// recurse into the logger. Native tests install it only in a private station.
class CopyFilesDuringConversion : public ILogOutputter
{
public:
  CopyFilesDuringConversion(HWND window, const std::string &files)
      : m_window(window), m_files(MSWindowsClipboardFileConverter().fromIClipboard(files))
  {
  }
  ~CopyFilesDuringConversion() override
  {
    if (m_files)
      GlobalFree(m_files);
  }
  void open(const QString &) override
  {
  }
  void close() override
  {
  }
  bool write(LogLevel::Level, const QString &message) override
  {
    if (!message.contains("bitmap:") || observed.exchange(true))
      return false;
    lockOwner = GetOpenClipboardWindow();
    if (lockOwner != nullptr || !m_files || !OpenClipboard(m_window))
      return false;
    if (EmptyClipboard() && SetClipboardData(CF_HDROP, m_files))
      m_files = nullptr;
    CloseClipboard();
    if (!m_files)
      sequence = GetClipboardSequenceNumber();
    return false;
  }

  std::atomic<bool> observed{false};
  std::atomic<HWND> lockOwner{nullptr};
  std::atomic<DWORD> sequence{0};

private:
  HWND m_window;
  HANDLE m_files;
};

std::vector<deskflow::WindowsClipboardImageFile::Result> waitFor(deskflow::WindowsClipboardImageFile &worker)
{
  QElapsedTimer time;
  time.start();
  while (time.elapsed() < 10000) {
    auto results = worker.take();
    if (!results.empty())
      return results;
    QTest::qWait(10);
  }
  return {};
}
} // namespace

void WindowsClipboardImageFileTests::encodesPixels_data()
{
  QTest::addColumn<int>("depth");
  QTest::addColumn<bool>("alpha");
  QTest::addColumn<bool>("topDown");
  QTest::newRow("24-bottom-up") << 24 << false << false;
  QTest::newRow("24-top-down") << 24 << false << true;
  QTest::newRow("32-opaque-bottom-up") << 32 << false << false;
  QTest::newRow("32-opaque-top-down") << 32 << false << true;
  QTest::newRow("32-alpha-bottom-up") << 32 << true << false;
  QTest::newRow("32-alpha-top-down") << 32 << true << true;
}

void WindowsClipboardImageFileTests::encodesPixels()
{
  QFETCH(int, depth);
  QFETCH(bool, alpha);
  QFETCH(bool, topDown);
  const auto png = deskflow::WindowsClipboardImageFile::encodePng(imageDib(depth, alpha, topDown));
  const auto image = QImage::fromData(png, "PNG");
  QCOMPARE(image.size(), QSize(2, 2));
  QCOMPARE(image.pixelColor(0, 0), QColor(255, 0, 0, alpha ? 127 : 255));
  QCOMPARE(image.pixelColor(1, 0), QColor(0, 255, 0, 255));
  QCOMPARE(image.pixelColor(0, 1), QColor(0, 0, 255, alpha ? 17 : 255));
  QCOMPARE(image.pixelColor(1, 1), QColor(255, 255, 255, 255));
}

void WindowsClipboardImageFileTests::compressesScreenshotLosslessly()
{
  BITMAPINFOHEADER header{};
  header.biSize = sizeof(header);
  header.biWidth = 512;
  header.biHeight = -384;
  header.biPlanes = 1;
  header.biBitCount = 32;
  header.biCompression = BI_RGB;

  QImage expected(header.biWidth, -header.biHeight, QImage::Format_ARGB32);
  expected.fill(qRgba(250, 250, 250, 255));
  for (int y = 32; y < 80; ++y)
    for (int x = 20; x < 455; ++x)
      expected.setPixel(x, y, qRgba(35, 115, 220, x < 50 ? 128 : 255));

  std::string dib(reinterpret_cast<const char *>(&header), sizeof(header));
  dib.append(reinterpret_cast<const char *>(expected.constBits()), expected.sizeInBytes());
  const auto png = deskflow::WindowsClipboardImageFile::encodePng(dib);
  QVERIFY2(png.size() < expected.sizeInBytes() / 8, "A flat screenshot should compress well below the raw pixels");
  QCOMPARE(QImage::fromData(png, "PNG").convertToFormat(expected.format()), expected);
}

void WindowsClipboardImageFileTests::rejectsInvalidImages()
{
  QVERIFY_EXCEPTION_THROWN(deskflow::WindowsClipboardImageFile::encodePng({}), std::exception);
  auto dib = imageDib(32, false, false);
  dib.resize(sizeof(BITMAPINFOHEADER) + 1);
  QVERIFY_EXCEPTION_THROWN(deskflow::WindowsClipboardImageFile::encodePng(dib), std::exception);
  dib = imageDib(32, false, false);
  const LONG width = LONG_MAX;
  std::memcpy(dib.data() + offsetof(BITMAPINFOHEADER, biWidth), &width, sizeof(width));
  QVERIFY_EXCEPTION_THROWN(deskflow::WindowsClipboardImageFile::encodePng(dib), std::exception);
}

void WindowsClipboardImageFileTests::publishesImageAndFile()
{
  if (!isolatedNativeClipboard())
    QSKIP("Native clipboard tests require opt-in and an isolated non-WinSta0 window station");
  QTemporaryDir cache;
  QVERIFY(cache.isValid());
  NativeClipboard native;
  const auto sequence = native.publish(imageDib(32, true, false));
  QVERIFY(sequence != 0);
  deskflow::WindowsClipboardImageFile worker(cache.path(), 1024 * 1024, {}, [] { return true; });
  worker.start("test", sequence);
  const auto results = waitFor(worker);
  QCOMPARE(results.size(), size_t{1});
  QCOMPARE(results.front().state, QString("ready"));
  MSWindowsClipboard clipboard(native.window);
  QVERIFY(clipboard.open(0));
  const bool owned = MSWindowsClipboard::isOwnedByDeskflow();
  const auto bitmap = clipboard.get(IClipboard::Format::Bitmap);
  const auto text = clipboard.get(IClipboard::Format::Text);
  const auto html = clipboard.get(IClipboard::Format::HTML);
  const auto refs = FileTransferFormat::unmarshall(clipboard.get(IClipboard::Format::Files));
  clipboard.close();
  QVERIFY(owned);
  QVERIFY(!bitmap.empty());
  QCOMPARE(text, std::string("Deskflow image file test"));
  QCOMPARE(html, std::string("<b>Deskflow image file test</b>"));
  QCOMPARE(refs.size(), size_t{1});
  const QImage image(QString::fromStdString(refs.front().path));
  QCOMPARE(image.pixelColor(0, 0), QColor(255, 0, 0, 127));
  const auto cleanup = deskflow::FileTransferCache::clean(cache.path());
  QCOMPARE(cleanup.removedBatches, quint32{0});
  QCOMPARE(cleanup.protectedBatches, quint32{1});
}

void WindowsClipboardImageFileTests::changedClipboardIsNotOverwritten()
{
  if (!isolatedNativeClipboard())
    QSKIP("Native clipboard tests require opt-in and an isolated non-WinSta0 window station");
  QTemporaryDir cache;
  NativeClipboard native;
  const auto oldSequence = native.publish(imageDib(24, false, false));
  auto lease = deskflow::FileTransferCache::lock(cache.path());
  deskflow::WindowsClipboardImageFile worker(cache.path(), 1024 * 1024, {}, [] { return true; });
  worker.start("old", oldSequence);
  // Hold the receive-cache lease while a second copy supersedes in-flight work.
  QTest::qWait(100);
  const auto newImage = imageDib(32, true, true);
  const auto newSequence = native.publish(newImage);
  QVERIFY(oldSequence && newSequence && oldSequence != newSequence);
  lease.reset();
  const auto results = waitFor(worker);
  QCOMPARE(results.size(), size_t{1});
  QCOMPARE(results.front().state, QString("cancelled"));
  QCOMPARE(GetClipboardSequenceNumber(), newSequence);
  MSWindowsClipboard clipboard(native.window);
  QVERIFY(clipboard.open(0));
  const auto bitmap = clipboard.get(IClipboard::Format::Bitmap);
  const bool files = clipboard.has(IClipboard::Format::Files);
  clipboard.close();
  QCOMPARE(bitmap.substr(0, newImage.size()), newImage);
  QVERIFY(!files);
}

void WindowsClipboardImageFileTests::copiedFilesAreNotOverwrittenByImage()
{
  if (!isolatedNativeClipboard())
    QSKIP("Native clipboard tests require opt-in and an isolated non-WinSta0 window station");
  QTemporaryDir cache;
  QVERIFY(cache.isValid());
  NativeClipboard native;
  const auto imageSequence = native.publish(imageDib(32, true, false));
  QVERIFY(imageSequence);
  auto lease = deskflow::FileTransferCache::lock(cache.path());
  deskflow::WindowsClipboardImageFile worker(cache.path(), 1024 * 1024, {}, [] { return true; });
  worker.start("old-image", imageSequence);
  QTest::qWait(100);
  const auto files = FileTransferFormat::marshall({{"C:/DeskflowTest/new-file.txt", 0}});
  const auto fileSequence = native.publishFiles(files);
  QVERIFY(fileSequence && fileSequence != imageSequence);
  lease.reset();
  const auto results = waitFor(worker);
  QCOMPARE(results.size(), size_t{1});
  QCOMPARE(results.front().state, QString("cancelled"));
  QCOMPARE(GetClipboardSequenceNumber(), fileSequence);
  MSWindowsClipboard clipboard(native.window);
  QVERIFY(clipboard.open(0));
  const auto preservedFiles = clipboard.get(IClipboard::Format::Files);
  const bool image = clipboard.has(IClipboard::Format::Bitmap);
  const bool owned = MSWindowsClipboard::isOwnedByDeskflow();
  clipboard.close();
  QCOMPARE(preservedFiles, files);
  QVERIFY(!image);
  QVERIFY(!owned);
  QCOMPARE(deskflow::FileTransferCache::inspect(cache.path()).managedBatches, quint32{0});
}

void WindowsClipboardImageFileTests::conversionReleasesClipboardAndRejectsNewFiles()
{
  if (!isolatedNativeClipboard())
    QSKIP("Native clipboard tests require opt-in and an isolated non-WinSta0 window station");
  QTemporaryDir cache;
  QVERIFY(cache.isValid());
  NativeClipboard native;
  const auto imageSequence = native.publish(imageDib(32, true, false));
  QVERIFY(imageSequence);
  const auto files = FileTransferFormat::marshall({{"C:/DeskflowTest/copied-during-conversion.txt", 0}});
  auto observer = std::make_unique<CopyFilesDuringConversion>(native.window, files);
  m_log.insert(observer.get());
  const auto removeObserver = qScopeGuard([&] { m_log.remove(observer.get()); });
  deskflow::WindowsClipboardImageFile worker(cache.path(), 1024 * 1024, {}, [] { return true; });
  worker.start("old-image", imageSequence);
  const auto results = waitFor(worker);
  QVERIFY(observer->observed.load());
  QCOMPARE(observer->lockOwner.load(), nullptr);
  const auto fileSequence = observer->sequence.load();
  QVERIFY(fileSequence && fileSequence != imageSequence);
  QCOMPARE(results.size(), size_t{1});
  QCOMPARE(results.front().state, QString("cancelled"));
  QCOMPARE(GetClipboardSequenceNumber(), fileSequence);
  MSWindowsClipboard clipboard(native.window);
  QVERIFY(clipboard.open(0));
  const auto preservedFiles = clipboard.get(IClipboard::Format::Files);
  const bool image = clipboard.has(IClipboard::Format::Bitmap);
  const bool owned = MSWindowsClipboard::isOwnedByDeskflow();
  clipboard.close();
  QCOMPARE(preservedFiles, files);
  QVERIFY(!image);
  QVERIFY(!owned);
  QCOMPARE(deskflow::FileTransferCache::inspect(cache.path()).managedBatches, quint32{0});
}

void WindowsClipboardImageFileTests::failedPngKeepsImage()
{
  if (!isolatedNativeClipboard())
    QSKIP("Native clipboard tests require opt-in and an isolated non-WinSta0 window station");
  QTemporaryDir cache;
  NativeClipboard native;
  const auto original = imageDib(32, true, false);
  const auto sequence = native.publish(original);
  QVERIFY(sequence);
  deskflow::WindowsClipboardImageFile worker(cache.path(), 1, {}, [] { return true; });
  worker.start("over-quota", sequence);
  const auto results = waitFor(worker);
  QCOMPARE(results.size(), size_t{1});
  QCOMPARE(results.front().state, QString("failed"));
  QCOMPARE(GetClipboardSequenceNumber(), sequence);
  MSWindowsClipboard clipboard(native.window);
  QVERIFY(clipboard.open(0));
  const auto bitmap = clipboard.get(IClipboard::Format::Bitmap);
  const bool files = clipboard.has(IClipboard::Format::Files);
  clipboard.close();
  QCOMPARE(bitmap.substr(0, original.size()), original);
  QVERIFY(!files);
}

void WindowsClipboardImageFileTests::cancelledRequestDoesNotPublish()
{
  if (!isolatedNativeClipboard())
    QSKIP("Native clipboard tests require opt-in and an isolated non-WinSta0 window station");
  QTemporaryDir cache;
  NativeClipboard native;
  const auto sequence = native.publish(imageDib(24, false, false));
  QVERIFY(sequence);
  auto lease = deskflow::FileTransferCache::lock(cache.path());
  deskflow::WindowsClipboardImageFile worker(cache.path(), 1024 * 1024, {}, [] { return true; });
  worker.start("cancelled", sequence);
  QTest::qWait(100);
  worker.cancel();
  lease.reset();
  const auto results = waitFor(worker);
  QCOMPARE(results.size(), size_t{1});
  QCOMPARE(results.front().state, QString("cancelled"));
  QCOMPARE(GetClipboardSequenceNumber(), sequence);
  QCOMPARE(deskflow::FileTransferCache::inspect(cache.path()).managedBatches, quint32{0});
}

void WindowsClipboardImageFileTests::replacementRequestWins()
{
  if (!isolatedNativeClipboard())
    QSKIP("Native clipboard tests require opt-in and an isolated non-WinSta0 window station");
  QTemporaryDir cache;
  NativeClipboard native;
  const auto sequence = native.publish(imageDib(32, false, false));
  QVERIFY(sequence);
  auto lease = deskflow::FileTransferCache::lock(cache.path());
  deskflow::WindowsClipboardImageFile worker(cache.path(), 1024 * 1024, {}, [] { return true; });
  worker.start("old", sequence);
  QTest::qWait(100);
  worker.start("new", sequence);
  lease.reset();
  auto results = waitFor(worker);
  if (results.size() < 2) {
    auto remaining = waitFor(worker);
    results.insert(results.end(), remaining.begin(), remaining.end());
  }
  QCOMPARE(results.size(), size_t{2});
  for (const auto &result : results) {
    if (result.id == "old")
      QCOMPARE(result.state, QString("cancelled"));
    else {
      QCOMPARE(result.id, QString("new"));
      QCOMPARE(result.state, QString("ready"));
      QCOMPARE(result.sequence, GetClipboardSequenceNumber());
    }
  }
  QCOMPARE(deskflow::FileTransferCache::inspect(cache.path()).managedBatches, quint32{1});
}

QTEST_GUILESS_MAIN(WindowsClipboardImageFileTests)
