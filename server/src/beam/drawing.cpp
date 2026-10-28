#include "drawing.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <gdiplus.h>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <atomic>
#include <cstdio>

namespace beam::drawing {
  namespace {
    using clock_t = std::chrono::steady_clock;
    struct stroke_t { command_t data; clock_t::time_point expires; };
    struct surface_t { HWND hwnd = nullptr; command_t geometry; };
    constexpr UINT update_message = WM_APP + 37;

    class overlay_t {
      std::mutex mutex;
      std::condition_variable ready;
      std::deque<command_t> pending;
      std::thread thread;
      DWORD thread_id = 0;
      bool initialized = false, available = false;
      std::atomic<bool> closing {false};
      std::vector<stroke_t> strokes; // Owned exclusively by the overlay thread.
      std::map<std::string, surface_t> surfaces;
      HWND timer_window = nullptr;
      bool reported_error = false;
      std::map<std::string, std::pair<clock_t::time_point, unsigned>> rates;

      static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM w, LPARAM l) {
        if (message == WM_NCHITTEST) return HTTRANSPARENT;
        if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
        return DefWindowProcW(window, message, w, l);
      }

      void render(bool dirty = false) {
        const auto now = clock_t::now();
        const auto previous_size = strokes.size();
        std::erase_if(strokes, [&](const auto &s) { return s.expires <= now; });
        dirty = dirty || previous_size != strokes.size();
        for (auto it = surfaces.begin(); it != surfaces.end();) {
          if (std::none_of(strokes.begin(), strokes.end(), [&](const auto &s) { return s.data.display == it->first; })) {
            DestroyWindow(it->second.hwnd); it = surfaces.erase(it);
          } else ++it;
        }
        if (strokes.empty()) { KillTimer(timer_window, 1); return; }
        auto next = clock_t::time_point::max();
        bool fading = false;
        for (const auto &s : strokes) {
          const auto start = s.expires - std::chrono::milliseconds(500);
          if (start <= now) fading = true;
          else next = std::min(next, start);
        }
        const auto delay = fading ? 50LL : std::max(1LL, (long long)std::chrono::duration_cast<std::chrono::milliseconds>(next - now).count());
        SetTimer(timer_window, 1, UINT(std::min(delay, 60000LL)), nullptr);
        if (!dirty && !fading) return; // Stable annotations need no periodic repaint.
        for (const auto &[name, surface] : surfaces) {
          const auto &g = surface.geometry;
          BITMAPINFO info {}; info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
          info.bmiHeader.biWidth = g.width; info.bmiHeader.biHeight = -g.height;
          info.bmiHeader.biPlanes = 1; info.bmiHeader.biBitCount = 32; info.bmiHeader.biCompression = BI_RGB;
          HDC screen = GetDC(nullptr), dc = CreateCompatibleDC(screen); void *pixels = nullptr;
          HBITMAP bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
          if (!dc || !bitmap || !pixels) {
            if (!reported_error) { std::fprintf(stderr, "Beam drawing: DIB allocation failed (%lu)\n", GetLastError()); reported_error = true; }
            if (bitmap) DeleteObject(bitmap); if (dc) DeleteDC(dc); ReleaseDC(nullptr, screen); continue;
          }
          const auto old = SelectObject(dc, bitmap);
          {
            Gdiplus::Bitmap image(g.width, g.height, g.width * 4, PixelFormat32bppPARGB, static_cast<BYTE *>(pixels));
            Gdiplus::Graphics painter(&image); painter.Clear(Gdiplus::Color(0, 0, 0, 0));
            painter.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            for (const auto &stroke : strokes) {
              if (stroke.data.display != name) continue;
              const int left = int(std::chrono::duration_cast<std::chrono::milliseconds>(stroke.expires - now).count());
              const BYTE opacity = alpha(stroke.data.opacity, left);
              const auto rgb = stroke.data.color;
              const float thickness = float(stroke.data.thickness);
              Gdiplus::Pen pen(Gdiplus::Color(opacity, BYTE(rgb >> 16), BYTE(rgb >> 8), BYTE(rgb)), thickness);
              pen.SetStartCap(Gdiplus::LineCapRound); pen.SetEndCap(Gdiplus::LineCapRound); pen.SetLineJoin(Gdiplus::LineJoinRound);
              std::vector<Gdiplus::PointF> points;
              for (const auto &p : stroke.data.points) points.emplace_back(float(p.x) * (g.width - 1) / 10000, float(p.y) * (g.height - 1) / 10000);
              if (points.size() == 1) {
                Gdiplus::SolidBrush brush(Gdiplus::Color(opacity, BYTE(rgb >> 16), BYTE(rgb >> 8), BYTE(rgb)));
                painter.FillEllipse(&brush, points[0].X - thickness/2, points[0].Y - thickness/2, thickness, thickness);
              } else painter.DrawLines(&pen, points.data(), INT(points.size()));
            }
            painter.Flush(Gdiplus::FlushIntentionSync);
          }
          POINT destination {g.x, g.y}, source {}; SIZE size {g.width, g.height};
          BLENDFUNCTION blend {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
          if (!UpdateLayeredWindow(surface.hwnd, screen, &destination, &size, dc, &source, 0, &blend, ULW_ALPHA) && !reported_error) {
            std::fprintf(stderr, "Beam drawing: UpdateLayeredWindow failed (%lu)\n", GetLastError()); reported_error = true;
          }
          const BOOL positioned = SetWindowPos(surface.hwnd, HWND_TOPMOST, g.x, g.y, g.width, g.height, SWP_NOACTIVATE | SWP_SHOWWINDOW);
          if (!positioned && !reported_error) { std::fprintf(stderr, "Beam drawing: SetWindowPos failed (%lu)\n", GetLastError()); reported_error = true; }
          SelectObject(dc, old); DeleteObject(bitmap); DeleteDC(dc); ReleaseDC(nullptr, screen);
        }
      }

      void consume() {
        std::deque<command_t> commands;
        { std::lock_guard lock(mutex); commands.swap(pending); }
        for (auto &c : commands) {
          if (c.clear) { std::erase_if(strokes, [&](const auto &s) { return s.data.owner == c.owner; }); continue; }
          const auto old = surfaces.find(c.display);
          if (old != surfaces.end() && (old->second.geometry.x != c.x || old->second.geometry.y != c.y ||
              old->second.geometry.width != c.width || old->second.geometry.height != c.height)) {
            DestroyWindow(old->second.hwnd); surfaces.erase(old);
            std::erase_if(strokes, [&](const auto &s) { return s.data.display == c.display; });
          }
          if (c.eraser) {
            std::erase_if(strokes, [&](const auto &s) { return erase_hits(c, s.data); });
            continue;
          }
          const auto now = clock_t::now();
          auto it = std::find_if(strokes.begin(), strokes.end(), [&](const auto &s) { return s.data.owner == c.owner && s.data.stroke == c.stroke; });
          if (it != strokes.end() && it->data.display == c.display && it->data.color == c.color &&
              it->data.thickness == c.thickness && it->data.opacity == c.opacity &&
              it->data.points.size() + c.points.size() <= 512) {
            it->data.points.insert(it->data.points.end(), c.points.begin(), c.points.end());
            it->expires = now + std::chrono::seconds(c.seconds);
          } else {
            if (strokes.size() >= 64) strokes.erase(strokes.begin());
            strokes.push_back({c, now + std::chrono::seconds(c.seconds)});
          }
          if (!surfaces.contains(c.display)) {
            if (surfaces.size() >= 4) continue;
            const HWND window = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
                L"BeamDrawingOverlay", L"Beam — рисование", WS_POPUP, c.x, c.y, c.width, c.height,
                nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
            if (window) surfaces.emplace(c.display, surface_t {window, c});
            else if (!reported_error) { std::fprintf(stderr, "Beam drawing: CreateWindow failed (%lu)\n", GetLastError()); reported_error = true; }
          }
        }
        render(true);
      }

      void run() {
        const HDESK previous_desktop = GetThreadDesktop(GetCurrentThreadId());
        const HDESK desktop = OpenInputDesktop(0, FALSE, DESKTOP_CREATEWINDOW | DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS);
        wchar_t desktop_name[128] {}; DWORD needed = 0;
        const bool desktop_ok = desktop && GetUserObjectInformationW(desktop, UOI_NAME, desktop_name, sizeof(desktop_name), &needed) &&
                                _wcsicmp(desktop_name, L"Default") == 0 && SetThreadDesktop(desktop);
        // Capture geometry uses physical pixels even when the host UI is scaled.
        if (const auto dpi = GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetThreadDpiAwarenessContext"))
          reinterpret_cast<HANDLE(WINAPI *)(HANDLE)>(dpi)((HANDLE)-4);
        // Never paint on the secure desktop or a hidden inherited service desktop.
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        MSG message {}; PeekMessageW(&message, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
        Gdiplus::GdiplusStartupInput input; ULONG_PTR token = 0;
        WNDCLASSW cls {}; cls.lpfnWndProc = window_proc; cls.hInstance = GetModuleHandleW(nullptr); cls.lpszClassName = L"BeamDrawingOverlay";
        const bool ok = desktop_ok && Gdiplus::GdiplusStartup(&token, &input, nullptr) == Gdiplus::Ok && RegisterClassW(&cls);
        if (ok) timer_window = CreateWindowExW(0, cls.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, cls.hInstance, nullptr);
        { std::lock_guard lock(mutex); thread_id = GetCurrentThreadId(); available = timer_window != nullptr; initialized = true; }
        ready.notify_all();
        if (available && !closing.load()) while (GetMessageW(&message, nullptr, 0, 0) > 0) {
          if (message.message == update_message) consume();
          else if (message.message == WM_TIMER && message.hwnd == timer_window) render();
          else { TranslateMessage(&message); DispatchMessageW(&message); }
        }
        for (const auto &[name, surface] : surfaces) DestroyWindow(surface.hwnd);
        if (timer_window) DestroyWindow(timer_window);
        if (ok) UnregisterClassW(cls.lpszClassName, cls.hInstance);
        if (token) Gdiplus::GdiplusShutdown(token);
        if (desktop) { if (desktop_ok) SetThreadDesktop(previous_desktop); CloseDesktop(desktop); }
      }
    public:
      overlay_t() { thread = std::thread([this] { run(); }); }
      ~overlay_t() {
        closing.store(true);
        { std::lock_guard lock(mutex); if (thread_id) PostThreadMessageW(thread_id, WM_QUIT, 0, 0); }
        if (thread.joinable()) thread.join();
      }
      bool submit(command_t c) {
        std::unique_lock lock(mutex);
        if (!ready.wait_for(lock, std::chrono::seconds(2), [&] { return initialized; }) || !available || pending.size() >= 128) return false;
        const auto now = clock_t::now();
        if (rates.size() >= 256) {
          std::erase_if(rates, [&](const auto &v) { return now - v.second.first > std::chrono::minutes(1); });
          if (rates.size() >= 256 && !rates.contains(c.owner)) return false;
        }
        auto &rate = rates[c.owner];
        if (now - rate.first >= std::chrono::seconds(1)) rate = {now, 0};
        if (++rate.second > 40) return false;
        const bool wake = pending.empty(); pending.push_back(std::move(c));
        if (!wake || PostThreadMessageW(thread_id, update_message, 0, 0)) {
          return true;
        }
        pending.pop_back(); return false;
      }
    };
  }
  bool submit(command_t c) { if (!valid(c)) return false; static overlay_t overlay; return overlay.submit(std::move(c)); }
}
#else
namespace beam::drawing {
  bool submit(command_t) { return false; }
}
#endif
