#include "pipwindow.h"
#include "pipgeometry.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>
#include <SDL_syswm.h>

namespace {
constexpr LONG Magic = 0x42505031; // BPP1. Layout is versioned, local to this build.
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
    bool addedClipChildren = false;
    DWORD deadline = 0, started = GetTickCount();
    LONG lastMove = 0, lastCommand = 0;
    HWND placedChild = nullptr;
    int header = 32, border = 4, grip = 16, dpi = 96;
    int gesture = 0;
    POINT origin{}, down{};
    BeamPipGeometry::Box box{};
    HFONT font = nullptr;

    ~Impl()
    {
        if (owner && shared && !detached) InterlockedExchange(&shared->stopped, 1);
        // The job contains only the helper we launched, never other Beam windows.
        if (job) CloseHandle(job);
        if (owner && !detached && process && WaitForSingleObject(process, 0) == WAIT_TIMEOUT)
            TerminateProcess(process, 0); // Fallback if a containing job prevented assignment.
        if (process) CloseHandle(process);
        if (ownerProcess) CloseHandle(ownerProcess);
        if (owner && IsWindow(pane)) DestroyWindow(pane);
        if (owner && addedClipChildren && IsWindow(main))
            SetWindowLongPtrW(main, GWL_STYLE, GetWindowLongPtrW(main, GWL_STYLE) & ~WS_CLIPCHILDREN);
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
        RECT area{}; GetClientRect(main, &area);
        box = BeamPipGeometry::constrain(box, area.right, area.bottom);
        SetWindowPos(pane, HWND_TOP, box.x, box.y, box.w, box.h, SWP_NOACTIVATE);
        if (HWND video = childWindow(); IsWindow(video)) {
            RECT r{}; GetWindowRect(video, &r); POINT p{r.left, r.top}; ScreenToClient(pane, &p);
            const int w = std::max(1, box.w - 2*border), h = std::max(1, box.h-header-grip);
            if (p.x != border || p.y != header || r.right-r.left != w || r.bottom-r.top != h)
                SetWindowPos(video, HWND_TOP, border, header, w, h, SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
            placedChild = video;
        }
    }
    void updateDpi()
    {
        dpi = GetDpiForWindow(main);
        header = 32*dpi/96; border = std::max(3, 4*dpi/96); grip = 16*dpi/96;
        if (font) DeleteObject(font);
        font = CreateFontW(-13*dpi/96, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                          DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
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
        SetParent(child, nullptr);
        SetWindowLongPtrW(child, GWL_STYLE, style);
        SetWindowLongPtrW(child, GWL_EXSTYLE, exStyle);
        SetWindowPos(child, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                     SWP_NOACTIVATE | SWP_FRAMECHANGED);
        SDL_SetWindowSize(sdl, 900, 600);
        SDL_SetWindowPosition(sdl, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
        SDL_ShowWindow(sdl);
        detached = true;
        InterlockedExchange(&shared->detached, 1);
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
            HBRUSH brush = CreateSolidBrush(RGB(29, 38, 54)); FillRect(dc, &r, brush); DeleteObject(brush);
            SetBkMode(dc, TRANSPARENT); SetTextColor(dc, RGB(233, 240, 252));
            HGDIOBJ oldFont = SelectObject(dc, self->font);
            RECT text{10, 0, std::max(10L, r.right - self->header * 2), self->header};
            DrawTextW(dc, L"BeamPiP · нажмите для обмена", -1, &text, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            HPEN pen = CreatePen(PS_SOLID, 2, RGB(210, 225, 245)); HGDIOBJ oldPen = SelectObject(dc, pen);
            int c = r.right - self->header / 2, y = self->header / 2, d = self->header / 6;
            MoveToEx(dc, c-d, y-d, nullptr); LineTo(dc, c+d, y+d);
            MoveToEx(dc, c+d, y-d, nullptr); LineTo(dc, c-d, y+d);
            c -= self->header;
            MoveToEx(dc, c-d, y+d, nullptr); LineTo(dc, c+d, y-d); LineTo(dc, c-d, y-d);
            MoveToEx(dc, c+d, y-d, nullptr); LineTo(dc, c+d, y+d);
            for (int i = 1; i <= 3; ++i) {
                MoveToEx(dc, r.right-4-i*4, r.bottom-4, nullptr); LineTo(dc, r.right-4, r.bottom-4-i*4);
            }
            SelectObject(dc, oldPen); DeleteObject(pen); SelectObject(dc, oldFont);
            if (!read(self->shared->ready)) {
                RECT body{8, self->header, r.right-8, r.bottom-8};
                DrawTextW(dc, L"Подключение…", -1, &body, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            }
            EndPaint(hwnd, &paint); return 0;
        }
        case WM_LBUTTONDOWN: {
            const int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
            if (y < self->header && x >= self->box.w - self->header) {
                InterlockedExchange(&self->shared->closeRequest, 1); return 0;
            }
            if (y < self->header && x >= self->box.w - self->header * 2) {
                InterlockedExchange(&self->shared->detachRequest, 1); return 0;
            }
            self->gesture = x >= self->box.w-self->grip || y >= self->box.h-self->grip ? 2 : 1;
            self->down = {x, y}; ClientToScreen(hwnd, &self->down);
            self->origin = {self->box.x, self->box.y};
            SetCapture(hwnd); return 0;
        }
        case WM_MOUSEMOVE:
            if (self->gesture) {
                POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}; ClientToScreen(hwnd, &point);
                RECT area{}; GetClientRect(self->main, &area);
                if (self->gesture == 1) {
                    self->box.x = self->origin.x + point.x - self->down.x;
                    self->box.y = self->origin.y + point.y - self->down.y;
                } else {
                    self->box = BeamPipGeometry::resize(self->box, point.x-self->down.x, point.y-self->down.y, area.right, area.bottom);
                    self->down = point;
                }
                self->box = BeamPipGeometry::constrain(self->box, area.right, area.bottom);
                self->place(); InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        case WM_LBUTTONUP:
            self->gesture = 0; ReleaseCapture(); return 0;
        case WM_CAPTURECHANGED: self->gesture = 0; return 0;
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT) {
                POINT point{}; GetCursorPos(&point); ScreenToClient(hwnd, &point);
                SetCursor(LoadCursorW(nullptr, point.x >= self->box.w-self->grip || point.y >= self->box.h-self->grip
                                             ? IDC_SIZENWSE : IDC_SIZEALL)); return TRUE;
            }
            break;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
};

bool BeamPipWindow::supported() { return true; }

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
    impl->addedClipChildren = !(GetWindowLongPtrW(impl->main, GWL_STYLE) & WS_CLIPCHILDREN);
    SetWindowLongPtrW(impl->main, GWL_STYLE, GetWindowLongPtrW(impl->main, GWL_STYLE) | WS_CLIPCHILDREN);
    impl->pane = CreateWindowExW(0, PaneClass, L"Beam · мини-экран", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
        impl->box.x, impl->box.y, impl->box.w, impl->box.h, impl->main, nullptr, cls.hInstance, impl.get());
    if (!impl->pane) return nullptr;
    impl->shared->ownerPid = GetCurrentProcessId();
    impl->shared->main = reinterpret_cast<uint64_t>(impl->main); impl->shared->pane = reinterpret_cast<uint64_t>(impl->pane);
    InterlockedExchange(&impl->shared->magic, Magic);
    return std::unique_ptr<BeamPipWindow>(new BeamPipWindow(std::move(impl)));
}

std::unique_ptr<BeamPipWindow> BeamPipWindow::attach(SDL_Window* sdl, const std::string& token)
{
    if (!validToken(token) || !sdl) return nullptr;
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
    SDL_RestoreWindow(sdl); // Do not inherit a maximized/minimized launcher into the child pane.
    impl->style = GetWindowLongPtrW(impl->child, GWL_STYLE); impl->exStyle = GetWindowLongPtrW(impl->child, GWL_EXSTYLE);
    SetWindowLongPtrW(impl->child, GWL_STYLE, (impl->style & ~(WS_OVERLAPPEDWINDOW | WS_POPUP | WS_MAXIMIZE | WS_MINIMIZE)) | WS_CHILD | WS_CLIPSIBLINGS);
    SetWindowLongPtrW(impl->child, GWL_EXSTYLE, impl->exStyle & ~(WS_EX_APPWINDOW | WS_EX_TOPMOST));
    SetLastError(0);
    if (!SetParent(impl->child, impl->pane) && GetLastError()) {
        SetWindowLongPtrW(impl->child, GWL_STYLE, impl->style);
        SetWindowLongPtrW(impl->child, GWL_EXSTYLE, impl->exStyle); return nullptr;
    }
    InterlockedExchange64(&impl->shared->child, reinterpret_cast<LONG64>(impl->child));
    const int scale = GetDpiForWindow(impl->main) * 100 / 96;
    const int border = std::max(3, 4*scale/100), header = 32*scale/100, grip = 16*scale/100;
    RECT r{}; GetClientRect(impl->pane, &r);
    SetWindowPos(impl->child, HWND_TOP, border, header, std::max(1L, r.right-2*border),
                 std::max(1L, r.bottom-header-grip), SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    InterlockedExchange(&impl->shared->ready, 1);
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Beam PiP: video attached inside session");
    return std::unique_ptr<BeamPipWindow>(new BeamPipWindow(std::move(impl)));
}

bool BeamPipWindow::isOwner() const { return m->owner; }
bool BeamPipWindow::ready() const { return read(m->shared->ready) != 0; }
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
        if (GetDpiForWindow(m->main) != static_cast<UINT>(m->dpi)) {
            m->updateDpi(); m->placedChild = nullptr; InvalidateRect(m->pane, nullptr, FALSE);
        }
        result.swap = InterlockedExchange(&m->shared->swap, 0) != 0;
        result.focus = InterlockedExchange(&m->shared->focus, 0) != 0;
        if (result.focus) SetFocus(m->main);
        const LONG serial = read(m->shared->moveSerial);
        if (serial != m->lastMove) {
            m->box.x = read(m->shared->moveX); m->box.y = read(m->shared->moveY); m->lastMove = serial;
        }
        // Resize the viewport only when bounds changed; never touch the video texture.
        RECT area{}, paneRect{}; GetClientRect(m->main, &area); GetWindowRect(m->pane, &paneRect);
        POINT p{paneRect.left, paneRect.top}; ScreenToClient(m->main, &p);
        auto constrained = BeamPipGeometry::constrain(m->box, area.right, area.bottom);
        if (p.x != constrained.x || p.y != constrained.y || paneRect.right-paneRect.left != constrained.w ||
            paneRect.bottom-paneRect.top != constrained.h || (ready() && m->placedChild != m->childWindow())) {
            m->place();
        }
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
    if (m->owner) return false;
    if (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_FOCUS_LOST && m->pressed) {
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
    InterlockedExchange(&m->shared->stopped, 1); ShowWindow(m->pane, SW_HIDE);
    if (HWND child = m->childWindow(); IsWindow(child)) PostMessageW(child, WM_CLOSE, 0, 0);
}
void BeamPipWindow::detach()
{
    if (!m->owner || !ready() || m->closing) return;
    // Release job ownership before telling the child it can outlive this session.
    m->releaseJob(); InterlockedExchange(&m->shared->detachCommand, 1);
}
void BeamPipWindow::setVisible(bool visible)
{
    if (m->owner && !m->closing) ShowWindow(m->pane, visible ? SW_SHOWNA : SW_HIDE);
}
#else
struct BeamPipWindow::Impl {};
bool BeamPipWindow::supported() { return false; }
std::unique_ptr<BeamPipWindow> BeamPipWindow::create(SDL_Window*, const std::string&) { return nullptr; }
std::unique_ptr<BeamPipWindow> BeamPipWindow::attach(SDL_Window*, const std::string&) { return nullptr; }
bool BeamPipWindow::isOwner() const { return false; }
bool BeamPipWindow::ready() const { return false; }
int BeamPipWindow::screen() const { return 0; }
void BeamPipWindow::publishScreen(int) {}
void BeamPipWindow::setProcessId(uint32_t) {}
BeamPipWindow::Update BeamPipWindow::poll() { return {}; }
bool BeamPipWindow::handleEvent(const SDL_Event&) { return false; }
uint32_t BeamPipWindow::switchScreen(int) { return 0; }
void BeamPipWindow::acknowledge(uint32_t, bool) {}
void BeamPipWindow::close() {}
void BeamPipWindow::detach() {}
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
