/**
 * @file src/beam/preview.cpp
 * @brief Idle-only, small desktop previews independent of the streaming capture pipeline.
 */
#include "src/beam/preview.h"
#include <algorithm>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>

#ifdef _WIN32
  #ifndef NOMINMAX
    #define NOMINMAX
  #endif
  #include <windows.h>
  #include <gdiplus.h>
  #include <objidl.h>
#endif

namespace beam::preview {
  namespace {
    using clock = std::chrono::steady_clock;
    struct cached_t {
      clock::time_point captured;
      std::vector<std::uint8_t> jpeg;
    };
    std::mutex cache_mutex;
    std::map<std::string, cached_t> cache;

    /**
     * @brief Capture a physical display directly into a bitmap no larger than 256 pixels.
     */
    std::vector<std::uint8_t> capture(const displays::display_t &display) {
#ifdef _WIN32
      if (display.width <= 0 || display.height <= 0 || display.is_virtual) {
        return {};
      }
      const double scale = 256.0 / std::max(display.width, display.height);
      const int width = std::max(2, static_cast<int>(display.width * scale) & ~1);
      const int height = std::max(2, static_cast<int>(display.height * scale) & ~1);
      HDC desktop = GetDC(nullptr);
      if (!desktop) {
        return {};
      }
      HDC target = CreateCompatibleDC(desktop);
      BITMAPINFO info {};
      info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
      info.bmiHeader.biWidth = width;
      info.bmiHeader.biHeight = -height;
      info.bmiHeader.biPlanes = 1;
      info.bmiHeader.biBitCount = 32;
      info.bmiHeader.biCompression = BI_RGB;
      void *pixels = nullptr;
      HBITMAP bitmap = CreateDIBSection(desktop, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
      if (!target || !bitmap || !pixels) {
        if (bitmap) DeleteObject(bitmap);
        if (target) DeleteDC(target);
        ReleaseDC(nullptr, desktop);
        return {};
      }
      const auto previous = SelectObject(target, bitmap);
      SetStretchBltMode(target, HALFTONE);
      SetBrushOrgEx(target, 0, 0, nullptr);
      const bool captured = StretchBlt(target, 0, 0, width, height, desktop,
                                      display.x, display.y, display.width, display.height,
                                      SRCCOPY | CAPTUREBLT);
      GdiFlush();
      std::vector<std::uint8_t> rgb;
      if (captured) {
        const auto begin = static_cast<std::uint8_t *>(pixels);
        rgb.assign(begin, begin + width * height * 4);
      }
      SelectObject(target, previous);
      DeleteObject(bitmap);
      DeleteDC(target);
      ReleaseDC(nullptr, desktop);
      if (rgb.empty()) {
        return {};
      }

      // Windows' JPEG encoder is independent of the streaming codec configuration.
      struct jpeg_runtime_t {
        ULONG_PTR token = 0;
        jpeg_runtime_t() {
          Gdiplus::GdiplusStartupInput input;
          if (Gdiplus::GdiplusStartup(&token, &input, nullptr) != Gdiplus::Ok) token = 0;
        }
        ~jpeg_runtime_t() {
          if (token) Gdiplus::GdiplusShutdown(token);
        }
      };
      static jpeg_runtime_t runtime;
      if (!runtime.token) return {};
      IStream *stream = nullptr;
      if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream))) return {};
      Gdiplus::Bitmap image(width, height, width * 4, PixelFormat32bppRGB, rgb.data());
      const CLSID jpeg_encoder {0x557cf401, 0x1a04, 0x11d3, {0x9a, 0x73, 0x00, 0x00, 0xf8, 0x1e, 0xf3, 0x2e}};
      ULONG quality = 60;
      Gdiplus::EncoderParameters parameters {};
      parameters.Count = 1;
      parameters.Parameter[0].Guid = Gdiplus::EncoderQuality;
      parameters.Parameter[0].Type = Gdiplus::EncoderParameterValueTypeLong;
      parameters.Parameter[0].NumberOfValues = 1;
      parameters.Parameter[0].Value = &quality;
      std::vector<std::uint8_t> jpeg;
      if (image.Save(stream, &jpeg_encoder, &parameters) == Gdiplus::Ok) {
        STATSTG stat {};
        HGLOBAL memory = nullptr;
        if (SUCCEEDED(stream->Stat(&stat, STATFLAG_NONAME)) && stat.cbSize.QuadPart <= 128 * 1024 &&
            SUCCEEDED(GetHGlobalFromStream(stream, &memory))) {
          if (auto bytes = static_cast<const std::uint8_t *>(GlobalLock(memory))) {
            jpeg.assign(bytes, bytes + static_cast<std::size_t>(stat.cbSize.QuadPart));
            GlobalUnlock(memory);
          }
        }
      }
      stream->Release();
      return jpeg;
#else
      return {};
#endif
    }
  }

  std::vector<std::uint8_t> get(const displays::display_t &display, bool capture_allowed) {
    std::lock_guard lock(cache_mutex);
    // Include geometry so a changed monitor layout never reuses another region's preview.
    const auto key = display.id + ":" + std::to_string(display.x) + ":" + std::to_string(display.y) +
                     ":" + std::to_string(display.width) + ":" + std::to_string(display.height);
    auto found = cache.find(key);
    const auto now = clock::now();
    if (found != cache.end() && (!capture_allowed || now - found->second.captured < std::chrono::seconds(15))) {
      return found->second.jpeg;
    }
    if (!capture_allowed) {
      return {};
    }
    if (cache.size() >= 16 && found == cache.end()) {
      cache.clear();
    }
    // Cache failures too, so a denied/unavailable desktop cannot cause repeated capture work.
    auto &entry = cache[key];
    entry.captured = now;
    entry.jpeg = capture(display);
    return entry.jpeg;
  }
}
