/*
 * SPDX-FileCopyrightText: (C) 2026 Deskflow FileCopy contributors
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */
#include "platform/WindowsClipboardImageFile.h"
#include "common/FileTransferCache.h"
#include "deskflow/FileTransferFormat.h"
#include "deskflow/WindowsFileAgentTransport.h"
#include "platform/MSWindowsClipboard.h"
#include "platform/MSWindowsClipboardBitmapConverter.h"
#include "platform/MSWindowsClipboardFacade.h"
#include "platform/MSWindowsClipboardFileConverter.h"
#include "platform/MSWindowsClipboardHTMLConverter.h"
#include "platform/MSWindowsClipboardUTF16Converter.h"

#include <QBuffer>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QImageWriter>
#include <QScopeGuard>
#include <QStorageInfo>
#include <QUuid>
#include <ShlObj_core.h>
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <limits>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>

namespace deskflow {
namespace {
constexpr quint64 maxImageBytes = 256ULL * 1024 * 1024;
constexpr quint64 maxTextBytes = 16ULL * 1024 * 1024;
struct Cancelled
{
};
void require(bool condition, const char *error)
{
  if (!condition)
    throw std::runtime_error(error);
}

using GlobalMemory = std::unique_ptr<void, decltype(&GlobalFree)>;
GlobalMemory memoryFor(const void *bytes, size_t size)
{
  GlobalMemory memory(GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, size), &GlobalFree);
  require(bool(memory), "image clipboard: allocation failed");
  auto *target = GlobalLock(memory.get());
  require(target != nullptr, "image clipboard: memory lock failed");
  std::memcpy(target, bytes, size);
  GlobalUnlock(memory.get());
  return memory;
}

struct NativeFormat
{
  UINT format;
  GlobalMemory memory;
};

void appendFormat(
    std::vector<NativeFormat> &formats, const IMSWindowsClipboardConverter &converter, const std::string &bytes
)
{
  GlobalMemory memory(converter.fromIClipboard(bytes), &GlobalFree);
  require(bool(memory), "image clipboard: native format conversion failed");
  formats.push_back({converter.getWin32Format(), std::move(memory)});
}

void dispatchMessages()
{
  MSG message{};
  while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }
}
} // namespace

QByteArray WindowsClipboardImageFile::encodePng(std::string_view dib)
{
  require(dib.size() >= sizeof(BITMAPINFOHEADER) && dib.size() <= maxImageBytes, "image file: invalid bitmap size");
  BITMAPINFOHEADER header{};
  std::memcpy(&header, dib.data(), sizeof(header));
  require(
      (header.biSize == sizeof(BITMAPINFOHEADER) || header.biSize == 52 || header.biSize == 56 ||
       header.biSize == sizeof(BITMAPV4HEADER) || header.biSize == sizeof(BITMAPV5HEADER)) &&
          header.biSize <= dib.size() && header.biPlanes == 1 && header.biWidth > 0 && header.biWidth <= 32768 &&
          header.biHeight != 0 && header.biHeight != (std::numeric_limits<LONG>::min)() &&
          header.biCompression == BI_RGB && (header.biBitCount == 24 || header.biBitCount == 32),
      "image file: unsupported canonical bitmap"
  );
  const auto width = quint64(header.biWidth);
  const auto height = quint64(std::abs(qint64(header.biHeight)));
  require(height <= 32768 && width * height * 4 <= maxImageBytes, "image file: decoded bitmap exceeds limit");
  const quint64 stride = ((width * header.biBitCount + 31) / 32) * 4;
  quint64 offset = header.biSize + quint64(header.biClrUsed) * sizeof(RGBQUAD);
  if (header.biSize == sizeof(BITMAPV5HEADER)) {
    BITMAPV5HEADER v5{};
    std::memcpy(&v5, dib.data(), sizeof(v5));
    if ((v5.bV5CSType == PROFILE_EMBEDDED || v5.bV5CSType == PROFILE_LINKED) && v5.bV5ProfileSize != 0) {
      const quint64 end = quint64(v5.bV5ProfileData) + v5.bV5ProfileSize;
      require(v5.bV5ProfileData >= offset && end <= dib.size(), "image file: invalid colour profile");
      if (v5.bV5ProfileData == offset)
        offset = end;
      else
        require(v5.bV5ProfileData >= offset + stride * height, "image file: colour profile overlaps pixels");
    }
  }
  require(offset <= dib.size() && stride * height <= dib.size() - offset, "image file: truncated pixels");
  const auto *pixels = reinterpret_cast<const unsigned char *>(dib.data()) + offset;
  bool alpha = false;
  if (header.biBitCount == 32) {
    for (quint64 y = 0; y < height && !alpha; ++y)
      for (quint64 x = 0; x < width && !alpha; ++x)
        alpha = pixels[y * stride + x * 4 + 3] != 0;
  }
  QImage image(int(width), int(height), QImage::Format_ARGB32);
  require(!image.isNull(), "image file: image allocation failed");
  for (quint64 y = 0; y < height; ++y) {
    const auto *source = pixels + (header.biHeight < 0 ? y : height - 1 - y) * stride;
    auto *target = reinterpret_cast<QRgb *>(image.scanLine(int(y)));
    for (quint64 x = 0; x < width; ++x) {
      const auto *pixel = source + x * (header.biBitCount / 8);
      target[x] = qRgba(pixel[2], pixel[1], pixel[0], alpha ? pixel[3] : 255);
    }
  }
  QByteArray png;
  QBuffer buffer(&png);
  require(buffer.open(QIODevice::WriteOnly), "image file: cannot open PNG buffer");
  QImageWriter writer(&buffer, "PNG");
  writer.setCompression(1);
  require(writer.write(image) && !png.isEmpty(), "image file: PNG encoding failed");
  return png;
}

struct WindowsClipboardImageFile::Impl
{
  struct Request
  {
    QString id;
    quint32 sequence;
    quint64 generation;
  };
  struct Snapshot
  {
    std::string bitmap;
    std::string text;
    std::string html;
    bool hasText = false;
    bool hasHtml = false;
    HWND owner = nullptr;
  };

  Impl(QString root, quint64 value, Wake callback, std::function<bool()> desktop)
      : cacheRoot(std::move(root)),
        limit(value),
        wake(std::move(callback)),
        desktopAvailable(desktop ? std::move(desktop) : fileagent::defaultDesktop)
  {
    changed = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    require(changed != nullptr, "image file: cannot create worker event");
  }
  ~Impl()
  {
    CloseHandle(changed);
  }

  void check(const Request &request, bool clipboard = true) const
  {
    if (stopping || request.generation != generation)
      throw Cancelled{};
    if (clipboard && desktopAvailable() && GetClipboardSequenceNumber() != request.sequence)
      throw Cancelled{};
  }

  void pause(const Request &request)
  {
    check(request);
    MsgWaitForMultipleObjects(1, &changed, FALSE, 25, QS_ALLINPUT);
    dispatchMessages();
    check(request);
  }

  void report(Result result)
  {
    {
      std::lock_guard lock(mutex);
      if (stopping)
        return;
      if (results.size() == 64)
        results.erase(results.begin());
      results.push_back(std::move(result));
    }
    // stop() synchronizes with the callback; detached disk work cannot later
    // invoke a host object that has already been destroyed.
    std::lock_guard lock(wakeMutex);
    if (!stopping && wake)
      wake();
  }

  void stop()
  {
    {
      std::lock_guard lock(mutex);
      stopping = true;
      ++generation;
      pending.reset();
    }
    SetEvent(changed);
    std::lock_guard lock(wakeMutex);
    wake = {};
  }

  bool open(const Request &request, MSWindowsClipboard &clipboard)
  {
    for (int attempt = 0; attempt < 80; ++attempt) {
      check(request);
      if (desktopAvailable() && clipboard.open(0))
        return true;
      pause(request);
    }
    return false;
  }

  Snapshot snapshot(const Request &request, HWND window)
  {
    MSWindowsClipboard clipboard(window);
    require(open(request, clipboard), "image clipboard: unavailable");
    auto close = qScopeGuard([&] { clipboard.close(); });
    check(request);
    if (!desktopAvailable() || !MSWindowsClipboard::isOwnedByDeskflow() || clipboard.has(IClipboard::Format::Files))
      throw Cancelled{};
    Snapshot result;
    result.owner = GetClipboardOwner();
    require(result.owner != nullptr, "image clipboard: missing owner");
    // Check native allocation sizes before invoking any converter. A remote
    // bitmap or HTML format must not cause unbounded memory copies.
    const UINT bitmapFormat = IsClipboardFormatAvailable(CF_DIB) ? CF_DIB : CF_DIBV5;
    for (const auto format : {bitmapFormat, UINT(CF_UNICODETEXT), RegisterClipboardFormatW(L"HTML Format")}) {
      if (!IsClipboardFormatAvailable(format))
        continue;
      const auto handle = GetClipboardData(format);
      const auto bytes = handle ? GlobalSize(handle) : 0;
      const auto maximum = format == CF_DIB || format == CF_DIBV5 ? maxImageBytes : maxTextBytes;
      require(handle && bytes > 0 && bytes <= maximum, "image clipboard: native format exceeds limit");
      if (format == CF_DIB || format == CF_DIBV5) {
        require(bytes >= sizeof(BITMAPINFOHEADER), "image clipboard: bitmap header missing");
        const auto *raw = GlobalLock(handle);
        require(raw != nullptr, "image clipboard: cannot inspect bitmap dimensions");
        BITMAPINFOHEADER header{};
        std::memcpy(&header, raw, sizeof(header));
        GlobalUnlock(handle);
        require(
            header.biWidth > 0 && header.biWidth <= 32768 && header.biHeight != 0 &&
                header.biHeight != (std::numeric_limits<LONG>::min)() && std::abs(qint64(header.biHeight)) <= 32768 &&
                quint64(header.biWidth) * quint64(std::abs(qint64(header.biHeight))) * 4 <= maxImageBytes,
            "image clipboard: decoded bitmap exceeds limit"
        );
        // Copy only the validated selected format. Asking Windows for an
        // unused DIBV5 can synthesize data and change the clipboard sequence.
        result.bitmap = clipboard.getBitmapData(bitmapFormat);
      }
    }
    require(clipboard.has(IClipboard::Format::Bitmap), "image clipboard: bitmap missing");
    result.hasText = clipboard.has(IClipboard::Format::Text);
    result.hasHtml = clipboard.has(IClipboard::Format::HTML);
    if (result.hasText)
      result.text = clipboard.get(IClipboard::Format::Text);
    if (result.hasHtml)
      result.html = clipboard.get(IClipboard::Format::HTML);
    require(clipboard.readSucceeded() && !result.bitmap.empty(), "image clipboard: snapshot failed");
    check(request);
    clipboard.close();
    close.dismiss();
    check(request);
    // GDI and pixel conversion use only owned bytes. A local copy can now
    // acquire the clipboard immediately and invalidate this request.
    result.bitmap = MSWindowsClipboardBitmapConverter(bitmapFormat).toIClipboard(std::string_view(result.bitmap));
    require(!result.bitmap.empty(), "image clipboard: snapshot failed");
    check(request);
    return result;
  }

  quint32 publish(
      const Request &request, const Snapshot &snapshot, const QString &path, HWND window, bool &filesPublished,
      bool &publicationStarted, quint32 &publicationSequence, bool &ownsPublication
  )
  {
    check(request);
    // Prepare every native allocation before EmptyClipboard. A disk, encoder,
    // serializer or allocation failure leaves the original image untouched.
    std::vector<NativeFormat> formats;
    const auto marker = RegisterClipboardFormatW(L"Deskflow Ownership");
    const auto effectFormat = RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT);
    require(marker && effectFormat, "image clipboard: cannot register formats");
    const char ownership = 0;
    formats.push_back({marker, memoryFor(&ownership, sizeof(ownership))});
    appendFormat(formats, MSWindowsClipboardBitmapConverter(), snapshot.bitmap);
    if (snapshot.hasText)
      appendFormat(formats, MSWindowsClipboardUTF16Converter(), snapshot.text);
    if (snapshot.hasHtml)
      appendFormat(formats, MSWindowsClipboardHTMLConverter(), snapshot.html);
    const DWORD effect = DROPEFFECT_COPY;
    formats.push_back({effectFormat, memoryFor(&effect, sizeof(effect))});
    const auto files = FileTransferFormat::marshall({{path.toUtf8().toStdString(), 0}});
    appendFormat(formats, MSWindowsClipboardFileConverter(), files);
    check(request);

    MSWindowsClipboard clipboard(window);
    require(open(request, clipboard), "image clipboard: unavailable for publication");
    bool opened = true;
    const auto close = qScopeGuard([&] {
      if (opened)
        clipboard.close();
    });
    HANDLE fileHandle = nullptr;
    HANDLE markerHandle = nullptr;
    std::exception_ptr failure;
    try {
      // The native clipboard lock serializes this commit with a new copy. Never
      // hold our command mutex across EmptyClipboard: Windows may synchronously
      // notify the previous owner, whose event thread can be calling cancel().
      check(request);
      if (!desktopAvailable() || !MSWindowsClipboard::isOwnedByDeskflow() || GetClipboardOwner() != snapshot.owner ||
          clipboard.has(IClipboard::Format::Files))
        throw Cancelled{};
      check(request);
      require(EmptyClipboard() != FALSE, "image clipboard: cannot acquire ownership");
      publicationStarted = true;
      MSWindowsClipboardFacade facade;
      bool published = true;
      for (auto &format : formats) {
        // EmptyClipboard can dispatch a synchronous ownership notification.
        // If it cancelled this job, restore the image formats but do not expose
        // its file. CF_HDROP is deliberately the last prepared format.
        if (format.format == CF_HDROP) {
          require(published, "image clipboard: cannot publish files after a format failure");
          if (stopping || request.generation != generation)
            throw Cancelled{};
        }
        auto *handle = format.memory.release();
        facade.write(handle, format.format);
        const bool accepted = facade.read(format.format) == handle;
        if (format.format == CF_HDROP) {
          filesPublished = accepted;
          fileHandle = accepted ? handle : nullptr;
        }
        if (format.format == marker)
          markerHandle = accepted ? handle : nullptr;
        published = published && accepted;
      }
      require(
          published && GetClipboardOwner() == window && MSWindowsClipboard::isOwnedByDeskflow(),
          "image clipboard: native publication failed"
      );
    } catch (...) {
      failure = std::current_exception();
    }
    clipboard.close();
    opened = false;
    // Windows may finish publishing synthesized formats during CloseClipboard.
    // Capture the final sequence only after closing, then reacquire the native
    // lock and prove this is still our exact publication, never a newer copy.
    if (publicationStarted) {
      for (int attempt = 0; attempt < 40 && !stopping; ++attempt) {
        if (desktopAvailable() && clipboard.open(0)) {
          opened = true;
          ownsPublication = GetClipboardOwner() == window &&
                            (!markerHandle || GetClipboardData(marker) == markerHandle) &&
                            (!fileHandle || GetClipboardData(CF_HDROP) == fileHandle);
          if (ownsPublication)
            publicationSequence = GetClipboardSequenceNumber();
          clipboard.close();
          opened = false;
          break;
        }
        MsgWaitForMultipleObjects(1, &changed, FALSE, 25, QS_ALLINPUT);
        dispatchMessages();
      }
    }
    if (failure)
      std::rethrow_exception(failure);
    if (!ownsPublication)
      throw Cancelled{};
    return publicationSequence;
  }

  void process(const Request &request, HWND window, bool user)
  {
    Result result{request.id, request.sequence, QStringLiteral("failed"), QStringLiteral("imageFileFailed")};
    QString root;
    QString batch;
    std::shared_ptr<QLockFile> lease;
    bool filesPublished = false;
    bool publicationStarted = false;
    bool ownsPublication = false;
    try {
      check(request);
      require(user && window, "image file: an ordinary user desktop is required");
      require(
          limit > 0 && limit <= FileTransferCache::maxLimitGiB * FileTransferCache::gibibyte,
          "image file: invalid cache limit"
      );
      const auto source = snapshot(request, window);
      check(request);
      const auto png = encodePng(source.bitmap);
      check(request);
      root = FileTransferCache::validatedRoot(cacheRoot);
      check(request);
      // QLockFile is nonblocking. Retry only on this worker, while the exact
      // clipboard generation remains current; never stall input dispatch.
      for (int attempt = 0; attempt < 40; ++attempt) {
        check(request);
        try {
          lease = FileTransferCache::lock(root);
          break;
        } catch (const std::exception &) {
          if (attempt == 39)
            throw;
          pause(request);
        }
      }
      check(request);
      const auto usage = FileTransferCache::inspect(root, [&] {
        return stopping || request.generation != generation ||
               (desktopAvailable() && GetClipboardSequenceNumber() != request.sequence);
      });
      check(request);
      QStorageInfo storage(root);
      FileTransferCache::requireCapacity(usage.bytes, quint64(png.size()) + 256, limit, storage.bytesAvailable());
      check(request);
      batch = FileTransferCache::createBatch(root);
      check(request);
      const auto name =
          QStringLiteral("Image-") + QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz")) +
          QStringLiteral("-") + QUuid::createUuid().toString(QUuid::WithoutBraces).left(8) + QStringLiteral(".png");
      const auto path = QDir(batch).filePath(QStringLiteral("files/") + name);
      QFile file(path);
      require(file.open(QIODevice::WriteOnly | QIODevice::NewOnly), "image file: cannot create PNG");
      const auto close = qScopeGuard([&] { file.close(); });
      for (qsizetype offset = 0; offset < png.size();) {
        check(request);
        const auto bytes = (std::min)(qsizetype(1024 * 1024), png.size() - offset);
        require(file.write(png.constData() + offset, bytes) == bytes, "image file: incomplete PNG write");
        offset += bytes;
      }
      require(file.flush(), "image file: PNG flush failed");
      file.close();
      check(request);
      result.sequence =
          publish(request, source, path, window, filesPublished, publicationStarted, result.sequence, ownsPublication);
      result.state = QStringLiteral("ready");
      result.error.clear();
    } catch (const Cancelled &) {
      result.state = QStringLiteral("cancelled");
      result.error.clear();
    } catch (...) {
      if (stopping || request.generation != generation ||
          (desktopAvailable() && GetClipboardSequenceNumber() != request.sequence && !publicationStarted)) {
        result.state = QStringLiteral("cancelled");
        result.error.clear();
      }
    }
    if (publicationStarted && result.state != QStringLiteral("ready") && !ownsPublication) {
      result.state = QStringLiteral("cancelled");
      result.error.clear();
    }
    // Once CF_HDROP was accepted, native consumers may hold the path even if
    // another format failed verification. Retain that managed batch for normal
    // cache cleanup; never turn a partial publication into a dangling path.
    if (!batch.isEmpty() && !filesPublished) {
      try {
        FileTransferCache::removeBatch(root, batch);
      } catch (...) {
        // A marked incomplete batch remains discoverable by the cache manager.
      }
    }
    lease.reset();
    report(std::move(result));
  }

  void run()
  {
    const bool user = fileagent::processIdentity() == fileagent::ProcessIdentity::User;
    HWND window = user ? CreateWindowExW(
                             0, L"STATIC", L"Deskflow Clipboard Image", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr,
                             GetModuleHandleW(nullptr), nullptr
                         )
                       : nullptr;
    const auto destroy = qScopeGuard([&] {
      if (window)
        DestroyWindow(window);
    });
    while (!stopping) {
      dispatchMessages();
      std::optional<Request> request;
      {
        std::lock_guard lock(mutex);
        request = std::move(pending);
        pending.reset();
      }
      if (request) {
        process(*request, window, user);
        continue;
      }
      MsgWaitForMultipleObjects(1, &changed, FALSE, INFINITE, QS_ALLINPUT);
    }
  }

  QString cacheRoot;
  quint64 limit;
  std::mutex mutex;
  std::mutex wakeMutex;
  Wake wake;
  std::function<bool()> desktopAvailable;
  HANDLE changed = nullptr;
  std::atomic_bool stopping{false};
  std::atomic<quint64> generation{0};
  std::optional<Request> pending;
  std::vector<Result> results;
};

WindowsClipboardImageFile::WindowsClipboardImageFile(
    QString cacheRoot, quint64 limit, Wake wake, std::function<bool()> desktopAvailable
)
    : m_impl(std::make_shared<Impl>(std::move(cacheRoot), limit, std::move(wake), std::move(desktopAvailable)))
{
  std::thread([state = m_impl] { state->run(); }).detach();
}
WindowsClipboardImageFile::~WindowsClipboardImageFile()
{
  m_impl->stop();
}
void WindowsClipboardImageFile::start(QString id, quint32 nativeSequence)
{
  std::optional<Result> superseded;
  {
    std::lock_guard lock(m_impl->mutex);
    if (m_impl->pending)
      superseded = Result{m_impl->pending->id, m_impl->pending->sequence, QStringLiteral("cancelled"), {}};
    m_impl->pending = Impl::Request{std::move(id), nativeSequence, ++m_impl->generation};
  }
  SetEvent(m_impl->changed);
  if (superseded)
    m_impl->report(std::move(*superseded));
}
void WindowsClipboardImageFile::cancel()
{
  std::optional<Result> cancelled;
  {
    std::lock_guard lock(m_impl->mutex);
    ++m_impl->generation;
    if (m_impl->pending) {
      cancelled = Result{m_impl->pending->id, m_impl->pending->sequence, QStringLiteral("cancelled"), {}};
      m_impl->pending.reset();
    }
  }
  SetEvent(m_impl->changed);
  if (cancelled)
    m_impl->report(std::move(*cancelled));
}
std::vector<WindowsClipboardImageFile::Result> WindowsClipboardImageFile::take()
{
  std::lock_guard lock(m_impl->mutex);
  std::vector<Result> results;
  results.swap(m_impl->results);
  return results;
}
} // namespace deskflow
