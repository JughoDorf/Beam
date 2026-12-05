#include "drawing_rust.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <gdiplus.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <string_view>
#include <mutex>
#include <thread>
#include <atomic>
#include <cstdio>

namespace beam::drawing {
  namespace {
    using clock_t = std::chrono::steady_clock;
    constexpr UINT update_message = WM_APP + 37;
    constexpr size_t max_strokes = 64;
    constexpr size_t max_stroke_points = 512;

    Geometry geometry(const command_t &command) {
      return {command.x, command.y, command.width, command.height};
    }

    class scene_t {
#ifdef BEAM_RUST_HOST
      std::unique_ptr<Canvas, decltype(&beam_drawing_destroy)> canvas {beam_drawing_create(), beam_drawing_destroy};

      static std::uint64_t milliseconds(clock_t::time_point now) {
        return std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
      }
#else
      struct stroke_t { command_t data; clock_t::time_point expires; };
      std::vector<stroke_t> strokes;
#endif
    public:
      void apply(command_t command, clock_t::time_point now) {
#ifdef BEAM_RUST_HOST
        const Batch batch {
          server_info::view(command.owner), server_info::view(command.stroke), server_info::view(command.display),
          geometry(command), {command.color, command.thickness, command.opacity}, command.seconds,
          command.eraser, command.clear, command.points.data(), command.points.size()
        };
        beam_drawing_apply(canvas.get(), &batch, milliseconds(now));
#else
        if (command.clear) {
          std::erase_if(strokes, [&](const auto &stroke) { return stroke.data.owner == command.owner; });
          return;
        }
        std::erase_if(strokes, [&](const auto &stroke) {
          return stroke.expires <= now || (stroke.data.display == command.display &&
                                          geometry(stroke.data) != geometry(command));
        });
        if (command.eraser) {
          std::erase_if(strokes, [&](const auto &stroke) { return erase_hits(command, stroke.data); });
          return;
        }
        const auto expires = now + std::chrono::seconds(command.seconds);
        const auto it = std::find_if(strokes.rbegin(), strokes.rend(), [&](const auto &stroke) {
          const auto &data = stroke.data;
          return data.owner == command.owner && data.stroke == command.stroke && data.display == command.display &&
                 data.color == command.color && data.thickness == command.thickness && data.opacity == command.opacity &&
                 data.points.size() + command.points.size() <= max_stroke_points;
        });
        if (it != strokes.rend()) {
          it->data.points.insert(it->data.points.end(), command.points.begin(), command.points.end());
          it->expires = expires;
        } else {
          if (strokes.size() == max_strokes) strokes.erase(strokes.begin());
          strokes.push_back({std::move(command), expires});
        }
#endif
      }

      UINT frame(clock_t::time_point now, bool &redraw, std::vector<Layer> &layers) {
        layers.clear();
#ifdef BEAM_RUST_HOST
        return beam_drawing_frame(canvas.get(), milliseconds(now), &redraw,
          [](void *out, const Layer *layer) noexcept {
            static_cast<std::vector<Layer> *>(out)->push_back(*layer);
          }, &layers);
#else
        const auto removed = std::erase_if(strokes, [&](const auto &stroke) { return stroke.expires <= now; });
        redraw = redraw || removed > 0;
        UINT next = 0;
        for (const auto &stroke : strokes) {
          const auto left = std::chrono::ceil<std::chrono::milliseconds>(stroke.expires - now).count();
          const auto delay = UINT(left > 500 ? left - 500 : std::min(left, 50LL));
          next = next == 0 ? delay : std::min(next, delay);
          redraw = redraw || left <= 500;
          const auto &data = stroke.data;
          layers.push_back({server_info::view(data.display), geometry(data), data.color,
                            data.thickness, alpha(data.opacity, int(left)), data.points.data(), data.points.size()});
        }
        return next;
#endif
      }
    };

    // Retain each active monitor's DIB and DC until the last stroke expires.
    // The paint thread owns both handles and the borrowed Rust frame views.
    struct surface_t {
      Geometry geometry;
      HWND hwnd = nullptr;
      HDC dc = nullptr;
      HBITMAP bitmap = nullptr;
      HGDIOBJ original = nullptr;
      void *pixels = nullptr;

      explicit surface_t(Geometry rectangle): geometry(rectangle) {}
      surface_t(const surface_t &) = delete;
      surface_t &operator=(const surface_t &) = delete;

      ~surface_t() {
        if (original) SelectObject(dc, original);
        if (bitmap) DeleteObject(bitmap);
        if (dc) DeleteDC(dc);
        if (hwnd) DestroyWindow(hwnd);
      }

      bool initialize(HDC screen) {
        BITMAPINFO info {};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = geometry.width;
        info.bmiHeader.biHeight = -geometry.height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        dc = CreateCompatibleDC(screen);
        if (!dc) return false;
        bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
        if (!bitmap || !pixels) return false;
        original = SelectObject(dc, bitmap);
        if (!original) return false;
        hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
          L"BeamDrawingOverlay", L"Beam — рисование", WS_POPUP, geometry.x, geometry.y, geometry.width, geometry.height,
          nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        return hwnd != nullptr;
      }
    };

    std::string_view display_name(const Layer &layer) {
      return {layer.display.data, layer.display.len};
    }

    class overlay_t {
      std::mutex mutex;
      std::condition_variable ready;
      std::deque<command_t> pending;
      std::thread thread;
      DWORD thread_id = 0;
      bool initialized = false, available = false;
      std::atomic<bool> closing {false};
      scene_t scene;
      std::vector<Layer> layers;
      std::map<std::string, std::unique_ptr<surface_t>, std::less<>> surfaces;
      HWND timer_window = nullptr;
      bool reported_error = false;
      std::map<std::string, std::pair<clock_t::time_point, unsigned>> rates;

      static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM w, LPARAM l) {
        if (message == WM_NCHITTEST) return HTTRANSPARENT;
        if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
        return DefWindowProcW(window, message, w, l);
      }

      void report_once(const char *action) {
        if (!reported_error) {
          std::fprintf(stderr, "Beam drawing: %s failed (%lu)\\n", action, GetLastError());
          reported_error = true;
        }
      }

      void render(bool redraw = false) {
        const auto delay = scene.frame(clock_t::now(), redraw, layers);
        if (delay == 0) KillTimer(timer_window, 1);
        else SetTimer(timer_window, 1, delay, nullptr);
        if (!redraw) return;

        std::erase_if(surfaces, [&](const auto &entry) {
          return std::none_of(layers.begin(), layers.end(), [&](const Layer &layer) {
            return entry.first == display_name(layer) && entry.second->geometry == layer.geometry;
          });
        });
        if (layers.empty()) return;
        HDC screen = GetDC(nullptr);
        if (!screen) {
          report_once("GetDC");
          return;
        }
        for (const auto &layer : layers) {
          const auto name = display_name(layer);
          if (surfaces.size() >= 4 || surfaces.contains(name)) continue;
          auto surface = std::make_unique<surface_t>(layer.geometry);
          if (surface->initialize(screen)) surfaces.emplace(std::string {name}, std::move(surface));
          else report_once("create overlay surface");
        }
        for (const auto &[name, surface] : surfaces) {
          const auto &g = surface->geometry;
          {
            Gdiplus::Bitmap image(g.width, g.height, g.width * 4, PixelFormat32bppPARGB, static_cast<BYTE *>(surface->pixels));
            Gdiplus::Graphics painter(&image);
            painter.Clear(Gdiplus::Color(0, 0, 0, 0));
            painter.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            for (const auto &layer : layers) {
              if (display_name(layer) != name) continue;
              const auto rgb = layer.color;
              const auto ink = Gdiplus::Color(layer.alpha, BYTE(rgb >> 16), BYTE(rgb >> 8), BYTE(rgb));
              const float width = float(layer.thickness);
              if (layer.count == 1) {
                const auto point = layer.points[0];
                Gdiplus::SolidBrush brush(ink);
                painter.FillEllipse(&brush, float(point.x) * (g.width - 1) / 10000 - width / 2,
                                     float(point.y) * (g.height - 1) / 10000 - width / 2, width, width);
              } else {
                std::array<Gdiplus::PointF, max_stroke_points> points;
                for (size_t i = 0; i < layer.count; ++i) {
                  points[i] = {float(layer.points[i].x) * (g.width - 1) / 10000,
                               float(layer.points[i].y) * (g.height - 1) / 10000};
                }
                Gdiplus::Pen pen(ink, width);
                pen.SetStartCap(Gdiplus::LineCapRound);
                pen.SetEndCap(Gdiplus::LineCapRound);
                pen.SetLineJoin(Gdiplus::LineJoinRound);
                painter.DrawLines(&pen, points.data(), INT(layer.count));
              }
            }
            painter.Flush(Gdiplus::FlushIntentionSync);
          }
          POINT destination {g.x, g.y}, source {};
          SIZE size {g.width, g.height};
          BLENDFUNCTION blend {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
          if (!UpdateLayeredWindow(surface->hwnd, screen, &destination, &size, surface->dc, &source, 0, &blend, ULW_ALPHA)) {
            report_once("UpdateLayeredWindow");
          }
          if (!IsWindowVisible(surface->hwnd) &&
              !SetWindowPos(surface->hwnd, HWND_TOPMOST, g.x, g.y, g.width, g.height, SWP_NOACTIVATE | SWP_SHOWWINDOW)) {
            report_once("SetWindowPos");
          }
        }
        ReleaseDC(nullptr, screen);
      }

      void consume() {
        std::deque<command_t> commands;
        { std::lock_guard lock(mutex); commands.swap(pending); }
        const auto now = clock_t::now();
        for (auto &command : commands) scene.apply(std::move(command), now);
        render(true);
      }

      void run() {
        layers.reserve(max_strokes);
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
        surfaces.clear();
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
