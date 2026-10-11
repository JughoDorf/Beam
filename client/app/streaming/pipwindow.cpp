#include "pipwindow.h"
#include "pipgeometry.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <algorithm>
#include <vector>
#include <SDL_syswm.h>

namespace {
constexpr LONG Magic = 0x42505033; // BPP3. Layout is versioned, local to this build.
constexpr wchar_t PaneClass[] = L"BeamIndependentPipPane1";
struct alignas(8) Mailbox {
    LONG magic;
    DWORD ownerPid;
    uint64_t main, pane;
    alignas(8) volatile LONG64 child;
    volatile LONG ready, stopped, detached, screen;
    volatile LONG swap, focus, detachRequest, detachCommand, closeRequest;
    volatile LONG commandApp, commandSerial, ackSerial, ackSuccess;
    volatile LONG moveX, moveY, moveSerial;
    volatile LONG visible, alpha;
};
LONG read(volatile LONG& value) { return InterlockedCompareExchange(&value, 0, 0); }
HWND window(SDL_Window* sdl)
{
    SDL_SysWMinfo info{}; SDL_VERSION(&info.version);
    return SDL_GetWindowWMInfo(sdl, &info) && info.subsystem == SDL_SYSWM_WINDOWS ? info.info.win.window : nullptr;
}
std::wstring mappingName(const std::string& token)
{
    return L"Local\\Beam.Pip." + std::wstring(token.begin(), token.end());
}
}

struct BeamPipWindow::Impl {
    bool owner = false, detached = false, pressed = false, moved = false, closing = false;
    SDL_Window* sdl = nullptr;
    HWND main = nullptr, pane = nullptr, child = nullptr;
    HANDLE mapping = nullptr, process = nullptr, ownerProcess = nullptr, job = nullptr;
    Mailbox* shared = nullptr;
    LONG_PTR style = 0, exStyle = 0;
    bool requestedVisible = true;
    int alpha = 184;
    DWORD deadline = 0, started = GetTickCount();
    LONG lastMove = 0, lastCommand = 0;
    bool paintedReady = false;
    HTHUMBNAIL thumbnail = nullptr;
    RECT thumbnailRect{};
    bool thumbnailVisible = false;
    int caption = 28, border = 2, grip = 16, dpi = 96, margin = 16, radius = 12;
    int gesture = 0;
    bool hovered = false, snapping = false;
    DWORD snapStarted = 0;
    int regionW = 0, regionH = 0;
    POINT origin{}, down{};
    BeamPipGeometry::Corner dockCorner = BeamPipGeometry::Corner::TopRight;
    BeamPipGeometry::Corner resizeCorner = BeamPipGeometry::Corner::BottomRight;
    BeamPipGeometry::Box gestureBox{}, snapFrom{};
    BeamPipGeometry::Box box{};
    HFONT font = nullptr;
    HWINEVENTHOOK hook = nullptr;

    ~Impl()
    {
        if (hook) UnhookWinEvent(hook);
        if (owner) { auto& list = followers(); list.erase(std::remove(list.begin(), list.end(), this), list.end()); }
        if (thumbnail) DwmUnregisterThumbnail(thumbnail);
        if (owner && shared && !detached) InterlockedExchange(&shared->stopped, 1);
        // The job contains only the helper we launched, never other Beam windows.
        if (job) CloseHandle(job);
        if (owner && !detached && process && WaitForSingleObject(process, 0) == WAIT_TIMEOUT)
            TerminateProcess(process, 0); // Fallback if a containing job prevented assignment.
        if (process) CloseHandle(process);
        if (ownerProcess) CloseHandle(ownerProcess);
        if (owner && IsWindow(pane)) DestroyWindow(pane);
        if (font) DeleteObject(font);
        if (shared) UnmapViewOfFile(shared);
        if (mapping) CloseHandle(mapping);
    }

    HWND childWindow() const
    {
        return shared ? reinterpret_cast<HWND>(InterlockedCompareExchange64(&shared->child, 0, 0)) : nullptr;
    }
    void place()
    {
        if (IsIconic(main)) return; // Preserve the preview bounds while minimized.
        RECT area{}; GetClientRect(main, &area);
        box = BeamPipGeometry::fit(box, area.right, area.bottom, caption);
        if (!gesture) {
            const auto target = BeamPipGeometry::dock(box, dockCorner, area.right, area.bottom, caption, margin);
            if (snapping) {
                const DWORD elapsed = GetTickCount()-snapStarted;
                if (elapsed >= 160) { snapping = false; box = target; }
                else {
                    const double t = elapsed/160.0, eased = 1.0-(1.0-t)*(1.0-t)*(1.0-t);
                    box.x = snapFrom.x+static_cast<int>((target.x-snapFrom.x)*eased);
                    box.y = snapFrom.y+static_cast<int>((target.y-snapFrom.y)*eased);
                    box = BeamPipGeometry::fit(box, area.right, area.bottom, caption);
                }
            } else box = target;
        }
        RECT rect{}; GetWindowRect(pane, &rect);
        POINT position{box.x, box.y}; ClientToScreen(main, &position);
        if (rect.left != position.x || rect.top != position.y || rect.right-rect.left != box.w || rect.bottom-rect.top != box.h)
            SetWindowPos(pane, nullptr, position.x, position.y, box.w, box.h, SWP_NOACTIVATE | SWP_NOZORDER);
        if (regionW != box.w || regionH != box.h) {
            // A native region clips both the pane and its GPU-composited video.
            HRGN region = CreateRoundRectRgn(0, 0, box.w+1, box.h+1, radius*2, radius*2);
            if (region && !SetWindowRgn(pane, region, TRUE)) DeleteObject(region);
            regionW = box.w; regionH = box.h;
            InvalidateRect(pane, nullptr, FALSE);
        }
        if (thumbnail) {
            RECT destination{border, border, box.w-border, std::max(border+1, box.h-caption)};
            SIZE source{};
            if (SUCCEEDED(DwmQueryThumbnailSourceSize(thumbnail, &source)) && source.cx > 0 && source.cy > 0) {
                // Scale only the compositor destination, never the decoder surface.
                const int availableW = destination.right-destination.left;
                const int availableH = destination.bottom-destination.top;
                const int width = std::min<int>(availableW, availableH*source.cx/source.cy);
                const int height = std::min<int>(availableH, availableW*source.cy/source.cx);
                destination.left += (availableW-width)/2; destination.right = destination.left+width;
                destination.top += (availableH-height)/2; destination.bottom = destination.top+height;
            }
            if (!EqualRect(&destination, &thumbnailRect)) {
                DWM_THUMBNAIL_PROPERTIES props{};
                props.dwFlags = DWM_TNP_RECTDESTINATION;
                props.rcDestination = destination;
                DwmUpdateThumbnailProperties(thumbnail, &props);
                thumbnailRect = destination;
            }
        }
    }
    void updateDpi()
    {
        dpi = GetDpiForWindow(main);
        caption = 28*dpi/96; border = std::max(1, 2*dpi/96); grip = 16*dpi/96;
        margin = 16*dpi/96; radius = 12*dpi/96;
        regionW = regionH = 0;
        if (font) DeleteObject(font);
        font = CreateFontW(-13*dpi/96, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                          DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    }
    int buttonAt(int x, int y) const
    {
        if (!captionButtons() || y < box.h-caption || y >= box.h || x >= box.w-grip) return 0;
        if (x >= box.w-grip-caption) return 2; // Close.
        if (x >= box.w-grip-caption*2) return 1; // Detach.
        return 0;
    }
    bool captionButtons() const { return hovered && box.w >= caption*2+grip*2+40*dpi/96; }
    void finishGesture(bool chooseCorner)
    {
        if (!gesture) return;
        RECT area{}; GetClientRect(main, &area);
        if (chooseCorner && moved) dockCorner = BeamPipGeometry::nearest(box, area.right, area.bottom);
        snapFrom = box; snapStarted = GetTickCount(); snapping = true;
        gesture = 0;
        if (GetCapture() == pane) ReleaseCapture();
    }
    void releaseJob()
    {
        if (!job) return;
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
        CloseHandle(job); job = nullptr;
    }
    void restoreChild()
    {
        // This executes in the child process, so SDL receives normal resize events.
        if (detached) return;
        SDL_CaptureMouse(SDL_FALSE);
        SDL_SetRelativeMouseMode(SDL_FALSE);
        SetWindowLongPtrW(child, GWL_STYLE, style);
        SetWindowLongPtrW(child, GWL_EXSTYLE, exStyle);
        SetWindowPos(child, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                     SWP_NOACTIVATE | SWP_FRAMECHANGED);
        SDL_SetWindowBordered(sdl, SDL_TRUE);
        SDL_SetWindowResizable(sdl, SDL_TRUE);
        SDL_SetWindowSize(sdl, 900, 600);
        SDL_SetWindowPosition(sdl, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
        SDL_ShowWindow(sdl);
        // SDL considers the source already shown, while its saved native style
        // came from hidden startup. Restore visibility and normal taskbar ownership.
        SetWindowLongPtrW(child, GWLP_HWNDPARENT, 0);
        SetWindowLongPtrW(child, GWL_EXSTYLE, exStyle);
        SetWindowLongPtrW(child, GWL_STYLE, style | WS_VISIBLE);
        SetWindowPos(child, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                     SWP_NOACTIVATE | SWP_FRAMECHANGED);
        ShowWindow(child, SW_SHOWNORMAL);
        detached = true;
        InterlockedExchange(&shared->detached, 1);
    }
    // Owners on this (UI) thread; WinEvent callbacks carry no context pointer.
    static std::vector<Impl*>& followers() { static std::vector<Impl*> list; return list; }
    // Windows reports every move and resize of the session window here, also while it runs
    // the modal title-bar drag or frame-resize loop, when Session's event loop (and poll())
    // is paused until the mouse is released. SDL replaces window subclasses, so this does
    // not rely on the SDL window procedure.
    static void CALLBACK ownerMoved(HWINEVENTHOOK, DWORD, HWND hwnd, LONG object, LONG child, DWORD, DWORD)
    {
        if (object != OBJID_WINDOW || child != CHILDID_SELF) return;
        for (Impl* self : followers())
            if (self->main == hwnd && !self->detached && !self->closing && IsWindow(self->pane)) self->place();
    }
    static LRESULT CALLBACK proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        Impl* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            self = static_cast<Impl*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
        switch (msg) {
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT paint{}; HDC dc = BeginPaint(hwnd, &paint);
            RECT r{}; GetClientRect(hwnd, &r);
            HBRUSH brush = CreateSolidBrush(RGB(23, 27, 35)); FillRect(dc, &r, brush); DeleteObject(brush);
            SetBkMode(dc, TRANSPARENT); SetTextColor(dc, RGB(233, 240, 252));
            HGDIOBJ oldFont = SelectObject(dc, self->font);
            const int cy = r.bottom-self->caption/2, unit = std::max(1, self->dpi/96);
            HPEN pen = CreatePen(PS_SOLID, std::max(1, 2*self->dpi/96), RGB(210, 225, 245));
            HGDIOBJ oldPen = SelectObject(dc, pen), oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
            const int iconX = self->grip;
            Rectangle(dc, iconX, cy-5*unit, iconX+12*unit, cy+3*unit);
            MoveToEx(dc, iconX+6*unit, cy+3*unit, nullptr); LineTo(dc, iconX+6*unit, cy+6*unit);
            MoveToEx(dc, iconX+3*unit, cy+6*unit, nullptr); LineTo(dc, iconX+9*unit, cy+6*unit);
            RECT text{iconX+18*unit, r.bottom-self->caption,
                      std::max(iconX+18*unit, self->box.w-self->grip-(self->captionButtons() ? self->caption*2 : 0)), r.bottom};
            DrawTextW(dc, L"BeamPiP", -1, &text, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            if (self->captionButtons()) {
                int c = r.right-self->grip-self->caption/2, d = self->caption/6;
                MoveToEx(dc, c-d, cy-d, nullptr); LineTo(dc, c+d, cy+d);
                MoveToEx(dc, c+d, cy-d, nullptr); LineTo(dc, c-d, cy+d);
                c -= self->caption;
                MoveToEx(dc, c-d, cy+d, nullptr); LineTo(dc, c+d, cy-d); LineTo(dc, c-d, cy-d);
                MoveToEx(dc, c+d, cy-d, nullptr); LineTo(dc, c+d, cy+d);
                // Small corner strokes advertise all four resize handles.
                for (int corner = 0; corner < 4; ++corner) {
                    const auto which = static_cast<BeamPipGeometry::Corner>(corner);
                    const int x = BeamPipGeometry::left(which) ? 5*unit : r.right-5*unit;
                    const int y = BeamPipGeometry::top(which) ? 5*unit : r.bottom-5*unit;
                    const int sx = BeamPipGeometry::left(which) ? 1 : -1;
                    const int sy = BeamPipGeometry::top(which) ? 1 : -1;
                    MoveToEx(dc, x, y+5*unit*sy, nullptr); LineTo(dc, x, y); LineTo(dc, x+5*unit*sx, y);
                }
            }
            SelectObject(dc, oldBrush); SelectObject(dc, oldPen); DeleteObject(pen); SelectObject(dc, oldFont);
            if (!read(self->shared->ready)) {
                RECT body{8, 8, r.right-8, std::max(9L, r.bottom-self->caption)};
                DrawTextW(dc, L"Подключение…", -1, &body, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            }
            EndPaint(hwnd, &paint); return 0;
        }
        case WM_LBUTTONDOWN: {
            const int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
            const int corner = BeamPipGeometry::cornerAt(x, y, self->box.w, self->box.h, self->grip);
            const int button = corner < 0 ? self->buttonAt(x, y) : 0;
            if (button == 2) {
                InterlockedExchange(&self->shared->closeRequest, 1); return 0;
            }
            if (button == 1) {
                InterlockedExchange(&self->shared->detachRequest, 1); return 0;
            }
            self->snapping = false;
            self->gesture = corner >= 0 ? 2 : 3;
            if (corner >= 0) self->resizeCorner = static_cast<BeamPipGeometry::Corner>(corner);
            self->gestureBox = self->box;
            self->moved = false;
            self->down = {x, y}; ClientToScreen(hwnd, &self->down);
            self->origin = {self->box.x, self->box.y};
            SetCapture(hwnd); return 0;
        }
        case WM_MOUSEMOVE:
            if (!self->hovered) {
                self->hovered = true; InvalidateRect(hwnd, nullptr, FALSE);
                TRACKMOUSEEVENT tracking{sizeof(TRACKMOUSEEVENT), TME_LEAVE, hwnd, 0}; TrackMouseEvent(&tracking);
            }
            if (self->gesture) {
                POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}; ClientToScreen(hwnd, &point);
                RECT area{}; GetClientRect(self->main, &area);
                if (self->gesture != 2) {
                    if (abs(point.x-self->down.x)+abs(point.y-self->down.y) >= 6) self->moved = true;
                    if (self->gesture == 3 && !self->moved) return 0;
                    self->box.x = self->origin.x + point.x - self->down.x;
                    self->box.y = self->origin.y + point.y - self->down.y;
                } else {
                    self->box = BeamPipGeometry::resizeCorner(self->gestureBox, self->resizeCorner,
                        point.x-self->down.x, point.y-self->down.y, area.right, area.bottom, self->caption);
                }
                self->box = BeamPipGeometry::fit(self->box, area.right, area.bottom, self->caption);
                self->place(); InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        case WM_MOUSELEAVE:
            if (!self->gesture) { self->hovered = false; InvalidateRect(hwnd, nullptr, FALSE); }
            return 0;
        case WM_LBUTTONUP:
            if (self->gesture == 3 && !self->moved) {
                InterlockedExchange(&self->shared->swap, 1); InterlockedExchange(&self->shared->focus, 1);
            }
            self->finishGesture(self->gesture != 2); return 0;
        case WM_CAPTURECHANGED: self->finishGesture(self->gesture != 2); return 0;
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT) {
                POINT point{}; GetCursorPos(&point); ScreenToClient(hwnd, &point);
                const int corner = BeamPipGeometry::cornerAt(point.x, point.y, self->box.w, self->box.h, self->grip);
                const wchar_t* cursor = corner < 0 ? (self->buttonAt(point.x, point.y) ? IDC_HAND : IDC_SIZEALL)
                    : (corner == 0 || corner == 3 ? IDC_SIZENWSE : IDC_SIZENESW);
                SetCursor(LoadCursorW(nullptr, cursor)); return TRUE;
            }
            break;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
};

bool BeamPipWindow::supported() { return true; }
bool BeamPipWindow::sourcePosition(const std::string& token, int& x, int& y)
{
    if (!validToken(token)) return false;
    HANDLE mapping = OpenFileMappingW(FILE_MAP_READ, FALSE, mappingName(token).c_str());
    if (!mapping) return false;
    auto shared = static_cast<const Mailbox*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, sizeof(Mailbox)));
    bool valid = false;
    if (shared && shared->magic == Magic && !shared->stopped) {
        HWND main = reinterpret_cast<HWND>(shared->main); DWORD pid = 0;
        GetWindowThreadProcessId(main, &pid);
        if (pid && pid == shared->ownerPid) {
            POINT point{};
            if (ClientToScreen(main, &point)) { x = point.x; y = point.y; valid = true; }
        }
    }
    if (shared) UnmapViewOfFile(shared);
    CloseHandle(mapping); return valid;
}

std::unique_ptr<BeamPipWindow> BeamPipWindow::create(SDL_Window* sdl, const std::string& token)
{
    if (!validToken(token) || !sdl) return nullptr;
    auto impl = std::make_unique<Impl>(); impl->owner = true; impl->sdl = sdl; impl->main = window(sdl);
    if (!impl->main) return nullptr;
    impl->mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(Mailbox), mappingName(token).c_str());
    if (!impl->mapping || GetLastError() == ERROR_ALREADY_EXISTS) return nullptr;
    impl->shared = static_cast<Mailbox*>(MapViewOfFile(impl->mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Mailbox)));
    if (!impl->shared) return nullptr;
    *impl->shared = {};
    WNDCLASSEXW cls{}; cls.cbSize = sizeof(cls); cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpfnWndProc = Impl::proc; cls.lpszClassName = PaneClass; cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    if (!RegisterClassExW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return nullptr;
    const int scale = GetDpiForWindow(impl->main) * 100 / 96;
    impl->updateDpi();
    RECT area{}; GetClientRect(impl->main, &area);
    impl->box = BeamPipGeometry::initial(area.right, area.bottom, scale);
    impl->pane = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, PaneClass, L"Beam · мини-экран", WS_POPUP,
        impl->box.x, impl->box.y, impl->box.w, impl->box.h, impl->main, nullptr, cls.hInstance, impl.get());
    if (!impl->pane) return nullptr;
    impl->shared->ownerPid = GetCurrentProcessId();
    impl->shared->main = reinterpret_cast<uint64_t>(impl->main); impl->shared->pane = reinterpret_cast<uint64_t>(impl->pane);
    InterlockedExchange(&impl->shared->alpha, impl->alpha);
    SetLayeredWindowAttributes(impl->pane, RGB(1, 2, 3), static_cast<BYTE>(impl->alpha), LWA_ALPHA);
    impl->place();
    // Keep the preview on the session window during drags; poll() alone would lag until release.
    Impl::followers().push_back(impl.get());
    impl->hook = SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE, nullptr, Impl::ownerMoved,
                                 GetCurrentProcessId(), GetWindowThreadProcessId(impl->main, nullptr), WINEVENT_OUTOFCONTEXT);
    InterlockedExchange(&impl->shared->magic, Magic);
    return std::unique_ptr<BeamPipWindow>(new BeamPipWindow(std::move(impl)));
}

std::unique_ptr<BeamPipWindow> BeamPipWindow::attach(SDL_Window* sdl, const std::string& token)
{
    if (!validToken(token) || !sdl) return nullptr;
    if (SDL_GetWindowFlags(sdl) & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_MINIMIZED)) return nullptr;
    auto impl = std::make_unique<Impl>(); impl->sdl = sdl; impl->child = window(sdl);
    if (!impl->child) return nullptr;
    impl->mapping = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, mappingName(token).c_str());
    if (!impl->mapping) return nullptr;
    impl->shared = static_cast<Mailbox*>(MapViewOfFile(impl->mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Mailbox)));
    if (!impl->shared || read(impl->shared->magic) != Magic || read(impl->shared->stopped)) return nullptr;
    impl->main = reinterpret_cast<HWND>(impl->shared->main); impl->pane = reinterpret_cast<HWND>(impl->shared->pane);
    DWORD mainPid = 0, panePid = 0;
    GetWindowThreadProcessId(impl->main, &mainPid); GetWindowThreadProcessId(impl->pane, &panePid);
    if (!mainPid || mainPid != impl->shared->ownerPid || panePid != mainPid || GetParent(impl->pane) != impl->main) return nullptr;
    impl->ownerProcess = OpenProcess(SYNCHRONIZE, FALSE, mainPid);
    if (!impl->ownerProcess) return nullptr;
    impl->style = (GetWindowLongPtrW(impl->child, GWL_STYLE) & ~(WS_CHILD | WS_POPUP | WS_MAXIMIZE | WS_MINIMIZE)) | WS_OVERLAPPEDWINDOW;
    impl->exStyle = (GetWindowLongPtrW(impl->child, GWL_EXSTYLE) &
        ~(WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT | WS_EX_TOPMOST)) | WS_EX_APPWINDOW;
    // Keep the source viewport fixed. DWM scales its live surface in the owner
    // process; corner dragging never calls DXGI ResizeBuffers on the helper.
    SetWindowLongPtrW(impl->child, GWL_EXSTYLE,
        (impl->exStyle & ~(WS_EX_APPWINDOW | WS_EX_TOPMOST | WS_EX_LAYERED)) |
        WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT);
    // Zero alpha permits DWM to discard the flip-model surface. Keep it at
    // 1/255 behind ordinary windows; it never intercepts input or activation.
    SetLayeredWindowAttributes(impl->child, 0, 1, LWA_ALPHA);
    POINT sourceOrigin{}; ClientToScreen(impl->main, &sourceOrigin);
    SetWindowPos(impl->child, nullptr, sourceOrigin.x, sourceOrigin.y, 0, 0,
                 SWP_NOACTIVATE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
    SDL_SetHint("SDL_WINDOW_ACTIVATE_WHEN_SHOWN", "0");
    SDL_ShowWindow(sdl);
    SDL_SetHint("SDL_WINDOW_ACTIVATE_WHEN_SHOWN", "1");
    SetWindowPos(impl->child, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE);
    InterlockedExchange64(&impl->shared->child, reinterpret_cast<LONG64>(impl->child));
    InterlockedExchange(&impl->shared->ready, 1);
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Beam PiP: fixed preview source ready for compositor scaling");
    return std::unique_ptr<BeamPipWindow>(new BeamPipWindow(std::move(impl)));
}

bool BeamPipWindow::isOwner() const { return m->owner; }
bool BeamPipWindow::ready() const { return read(m->shared->ready) != 0; }
bool BeamPipWindow::detachPending() const { return !m->owner && read(m->shared->detachCommand) != 0; }
int BeamPipWindow::screen() const { return read(m->shared->screen); }
void BeamPipWindow::publishScreen(int app) { if (!m->owner) InterlockedExchange(&m->shared->screen, app); }

void BeamPipWindow::setProcessId(uint32_t pid)
{
    if (!m->owner || !pid || pid == GetCurrentProcessId()) return;
    m->process = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE | PROCESS_SET_QUOTA, FALSE, pid);
    if (!m->process) { close(); return; }
    m->job = CreateJobObjectW(nullptr, nullptr);
    if (m->job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{}; limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!SetInformationJobObject(m->job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)) ||
            !AssignProcessToJobObject(m->job, m->process)) { CloseHandle(m->job); m->job = nullptr; }
    }
}

BeamPipWindow::Update BeamPipWindow::poll()
{
    Update result;
    if (m->detached) { result.detached = true; return result; }
    if (m->owner) {
        if (read(m->shared->detached)) {
            m->detached = true; m->releaseJob(); result.detached = true; return result;
        }
        if (!IsWindow(m->main) || (ready() && !IsWindow(m->childWindow())) ||
            (m->process && WaitForSingleObject(m->process, 0) != WAIT_TIMEOUT) ||
            (!ready() && GetTickCount()-m->started > 45000)) { result.ended = true; return result; }
        if (InterlockedExchange(&m->shared->closeRequest, 0)) close();
        if (m->closing) { result.ended = GetTickCount()-m->deadline < 0x80000000; return result; }
        if (InterlockedExchange(&m->shared->detachRequest, 0)) detach();
        if (read(m->shared->detachCommand)) return result;
        if (GetDpiForWindow(m->main) != static_cast<UINT>(m->dpi)) {
            m->updateDpi(); InvalidateRect(m->pane, nullptr, FALSE);
        }
        result.swap = InterlockedExchange(&m->shared->swap, 0) != 0;
        result.focus = InterlockedExchange(&m->shared->focus, 0) != 0;
        if (result.focus) SetFocus(m->main);
        const LONG serial = read(m->shared->moveSerial);
        if (serial != m->lastMove) {
            m->box.x = read(m->shared->moveX); m->box.y = read(m->shared->moveY); m->lastMove = serial;
            RECT area{}; GetClientRect(m->main, &area);
            m->dockCorner = BeamPipGeometry::nearest(m->box, area.right, area.bottom);
            m->snapFrom = m->box; m->snapStarted = GetTickCount(); m->snapping = true;
        }
        if (ready() && !m->thumbnail) {
            if (FAILED(DwmRegisterThumbnail(m->pane, m->childWindow(), &m->thumbnail))) {
                close(); result.ended = true; return result;
            }
            DWM_THUMBNAIL_PROPERTIES props{};
            props.dwFlags = DWM_TNP_SOURCECLIENTAREAONLY | DWM_TNP_OPACITY;
            props.fSourceClientAreaOnly = TRUE; props.opacity = 255;
            DwmUpdateThumbnailProperties(m->thumbnail, &props);
        }
        // Follow main-window movement and visibility without resizing the source.
        m->place();
        // The owned top-level pane follows the main window's Z order automatically.
        const bool visible = m->requestedVisible && IsWindowVisible(m->main) && !IsIconic(m->main);
        if (!visible && m->gesture) m->finishGesture(m->gesture != 2);
        if ((IsWindowVisible(m->pane) != FALSE) != visible) ShowWindow(m->pane, visible ? SW_SHOWNA : SW_HIDE);
        if (visible) {
            // SDL can raise its owner above a NOACTIVATE owned popup during a
            // fullscreen/topmost transition. Keep the pane directly above the
            // owner, while leaving unrelated foreground windows above both.
            const bool mainTop = GetWindowLongPtrW(m->main, GWL_EXSTYLE) & WS_EX_TOPMOST;
            if (!mainTop && (GetWindowLongPtrW(m->pane, GWL_EXSTYLE) & WS_EX_TOPMOST))
                SetWindowPos(m->pane, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            HWND above = GetWindow(m->main, GW_HWNDPREV);
            if (above != m->pane) {
                if (!mainTop && above && (GetWindowLongPtrW(above, GWL_EXSTYLE) & WS_EX_TOPMOST)) above = nullptr;
                SetWindowPos(m->pane, above ? above : mainTop ? HWND_TOPMOST : HWND_TOP,
                             0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            }
        }
        if (m->thumbnail && m->thumbnailVisible != visible) {
            DWM_THUMBNAIL_PROPERTIES props{}; props.dwFlags = DWM_TNP_VISIBLE; props.fVisible = visible;
            DwmUpdateThumbnailProperties(m->thumbnail, &props); m->thumbnailVisible = visible;
        }
        InterlockedExchange(&m->shared->visible, visible ? 1 : 0);
        POINT cursor{}; GetCursorPos(&cursor); ScreenToClient(m->main, &cursor);
        const bool hovered = m->gesture || (visible && cursor.x >= m->box.x && cursor.y >= m->box.y &&
            cursor.x < m->box.x+m->box.w && cursor.y < m->box.y+m->box.h);
        if (m->hovered != hovered) { m->hovered = hovered; InvalidateRect(m->pane, nullptr, FALSE); }
        const int targetAlpha = hovered ? 255 : 184;
        const int nextAlpha = m->alpha + std::clamp(targetAlpha-m->alpha, -12, 12);
        if (nextAlpha != m->alpha) {
            m->alpha = nextAlpha;
            InterlockedExchange(&m->shared->alpha, nextAlpha);
            SetLayeredWindowAttributes(m->pane, RGB(1, 2, 3), static_cast<BYTE>(nextAlpha), LWA_ALPHA);
        }
        if (ready() && !m->paintedReady) { m->paintedReady = true; InvalidateRect(m->pane, nullptr, FALSE); }
        result.ackSerial = read(m->shared->ackSerial); result.ackSuccess = read(m->shared->ackSuccess) != 0;
    } else {
        if (!IsWindow(m->pane) || !IsWindow(m->child) || read(m->shared->stopped) ||
            WaitForSingleObject(m->ownerProcess, 0) != WAIT_TIMEOUT) { result.ended = true; return result; }
        if (read(m->shared->detachCommand)) {
            m->restoreChild(); result.detached = true; return result;
        }
        const LONG serial = read(m->shared->commandSerial);
        if (serial != m->lastCommand) {
            m->lastCommand = serial; result.commandSerial = serial; result.commandApp = read(m->shared->commandApp);
        }
    }
    return result;
}

bool BeamPipWindow::handleEvent(const SDL_Event& event)
{
    if (m->owner || m->detached) return false;
    if (event.type == SDL_WINDOWEVENT && (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST || event.window.event == SDL_WINDOWEVENT_HIDDEN) && m->pressed) {
        m->pressed = false; SDL_CaptureMouse(SDL_FALSE);
    }
    if (event.type == SDL_MOUSEBUTTONDOWN && event.button.button == SDL_BUTTON_LEFT) {
        m->pressed = true; m->moved = false;
        m->down = {event.button.x, event.button.y}; ClientToScreen(m->child, &m->down);
        RECT pane{}; GetWindowRect(m->pane, &pane); m->origin = {pane.left, pane.top}; ScreenToClient(m->main, &m->origin);
        SDL_CaptureMouse(SDL_TRUE);
    } else if (event.type == SDL_MOUSEMOTION && m->pressed) {
        POINT point{event.motion.x, event.motion.y}; ClientToScreen(m->child, &point);
        int dx = point.x-m->down.x, dy = point.y-m->down.y;
        if (abs(dx)+abs(dy) >= 6) m->moved = true;
        if (m->moved) {
            InterlockedExchange(&m->shared->moveX, m->origin.x+dx); InterlockedExchange(&m->shared->moveY, m->origin.y+dy);
            InterlockedIncrement(&m->shared->moveSerial);
        }
    } else if (event.type == SDL_MOUSEBUTTONUP && event.button.button == SDL_BUTTON_LEFT) {
        if (m->pressed && !m->moved) { InterlockedExchange(&m->shared->swap, 1); InterlockedExchange(&m->shared->focus, 1); }
        m->pressed = false; SDL_CaptureMouse(SDL_FALSE);
    }
    // PiP is a local preview: no mouse, touch, keyboard or gamepad input reaches the host.
    switch (event.type) {
    case SDL_KEYDOWN: case SDL_KEYUP: case SDL_TEXTINPUT: case SDL_TEXTEDITING:
    case SDL_MOUSEBUTTONDOWN: case SDL_MOUSEBUTTONUP: case SDL_MOUSEMOTION: case SDL_MOUSEWHEEL:
    case SDL_FINGERDOWN: case SDL_FINGERMOTION: case SDL_FINGERUP:
    case SDL_CONTROLLERBUTTONDOWN: case SDL_CONTROLLERBUTTONUP: case SDL_CONTROLLERAXISMOTION:
        return true;
    default: return false;
    }
}

uint32_t BeamPipWindow::switchScreen(int app)
{
    if (!m->owner || !ready() || m->closing) return 0;
    InterlockedExchange(&m->shared->commandApp, app);
    return InterlockedIncrement(&m->shared->commandSerial);
}
void BeamPipWindow::acknowledge(uint32_t serial, bool success)
{
    if (m->owner) return;
    InterlockedExchange(&m->shared->ackSuccess, success ? 1 : 0);
    InterlockedExchange(&m->shared->ackSerial, serial);
}
void BeamPipWindow::close()
{
    if (!m->owner || m->closing) return;
    m->closing = true; m->deadline = GetTickCount()+3000;
    InterlockedExchange(&m->shared->stopped, 1); InterlockedExchange(&m->shared->visible, 0); ShowWindow(m->pane, SW_HIDE);
    if (HWND child = m->childWindow(); IsWindow(child)) PostMessageW(child, WM_CLOSE, 0, 0);
}
void BeamPipWindow::requestSwap()
{
    if (m->owner && ready() && !m->closing) InterlockedExchange(&m->shared->swap, 1);
}
void BeamPipWindow::detach()
{
    if (!m->owner || !ready() || m->closing) return;
    // Release the compositor's source reference before the helper restores a
    // resizable swapchain. Otherwise ResizeBuffers can wait on the thumbnail.
    if (m->thumbnail) {
        DwmUnregisterThumbnail(m->thumbnail); m->thumbnail = nullptr;
        DwmFlush();
    }
    ShowWindow(m->pane, SW_HIDE);
    // Release job ownership before telling the child it can outlive this session.
    m->releaseJob(); InterlockedExchange(&m->shared->detachCommand, 1);
}
void BeamPipWindow::setVisible(bool visible)
{
    if (m->owner && !m->closing) {
        m->requestedVisible = visible;
        if ((IsWindowVisible(m->pane) != FALSE) != visible) ShowWindow(m->pane, visible ? SW_SHOWNA : SW_HIDE);
        InterlockedExchange(&m->shared->visible, visible ? 1 : 0);
    }
}
#else
struct BeamPipWindow::Impl {};
bool BeamPipWindow::supported() { return false; }
bool BeamPipWindow::sourcePosition(const std::string&, int&, int&) { return false; }
std::unique_ptr<BeamPipWindow> BeamPipWindow::create(SDL_Window*, const std::string&) { return nullptr; }
std::unique_ptr<BeamPipWindow> BeamPipWindow::attach(SDL_Window*, const std::string&) { return nullptr; }
bool BeamPipWindow::isOwner() const { return false; }
bool BeamPipWindow::ready() const { return false; }
bool BeamPipWindow::detachPending() const { return false; }
int BeamPipWindow::screen() const { return 0; }
void BeamPipWindow::publishScreen(int) {}
void BeamPipWindow::setProcessId(uint32_t) {}
BeamPipWindow::Update BeamPipWindow::poll() { return {}; }
bool BeamPipWindow::handleEvent(const SDL_Event&) { return false; }
uint32_t BeamPipWindow::switchScreen(int) { return 0; }
void BeamPipWindow::acknowledge(uint32_t, bool) {}
void BeamPipWindow::close() {}
void BeamPipWindow::detach() {}
void BeamPipWindow::requestSwap() {}
void BeamPipWindow::setVisible(bool) {}
#endif

BeamPipWindow::BeamPipWindow(std::unique_ptr<Impl> impl) : m(std::move(impl)) {}
BeamPipWindow::~BeamPipWindow() = default;
bool BeamPipWindow::validToken(const std::string& token)
{
    if (token.size() != 32) return false;
    for (char c : token) if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    return true;
}
