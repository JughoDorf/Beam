#define SDL_MAIN_HANDLED
#include "../../app/streaming/pipwindow.h"
#include <SDL_syswm.h>
#include <windows.h>
#include <dwmapi.h>
#include <cassert>
#include <iostream>

HWND native(SDL_Window* w)
{
    SDL_SysWMinfo info{}; SDL_VERSION(&info.version); assert(SDL_GetWindowWMInfo(w, &info));
    return info.info.win.window;
}
void pump()
{
    SDL_Event e; while (SDL_PollEvent(&e)) {}
}
// Only the Win32 queue, the way Windows' own modal move/size loop pumps it: no SDL, no poll().
void pumpNative()
{
    MSG msg; while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
}
void click(BeamPipWindow& child)
{
    SDL_Event e{}; e.type = SDL_MOUSEBUTTONDOWN; e.button.button = SDL_BUTTON_LEFT; e.button.x = 30; e.button.y = 30;
    assert(child.handleEvent(e)); e.type = SDL_MOUSEBUTTONUP; assert(child.handleEvent(e));
}
int main()
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    SDL_SetMainReady(); assert(SDL_Init(SDL_INIT_VIDEO) == 0);
    auto main = SDL_CreateWindow("Beam PiP owned UI test", 0, 0, 900, 600, SDL_WINDOW_HIDDEN | SDL_WINDOW_RESIZABLE);
    auto video = SDL_CreateWindow("Beam PiP owned video test", 0, 0, 960, 540,
        SDL_WINDOW_HIDDEN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_BORDERLESS | SDL_WINDOW_SKIP_TASKBAR);
    assert(main && video);
    std::string token(32, 'a'); // Synthetic mailbox name, unique to this test process.
    for (unsigned i = 0; i < 8; ++i) token[i] = "0123456789abcdef"[(GetCurrentProcessId() >> (4*i)) & 15];
    assert(!BeamPipWindow::validToken("../bad"));
    int sourceX = 0, sourceY = 0;
    assert(!BeamPipWindow::sourcePosition(token, sourceX, sourceY));
    assert(!BeamPipWindow::attach(video, token));
    const auto mainStyle = GetWindowLongPtrW(native(main), GWL_STYLE);
    auto owner = BeamPipWindow::create(main, token); assert(owner && owner->isOwner() && !owner->ready());
    assert(BeamPipWindow::sourcePosition(token, sourceX, sourceY));
    assert(!BeamPipWindow::create(main, token)); // Never attach to someone else's mapping.
    SDL_MaximizeWindow(video);
    for (int i = 0; i < 20; ++i) { pump(); SDL_Delay(10); }
    assert(!BeamPipWindow::attach(video, token)); // Fixed source requires the normal hidden window created by Session.
    SDL_DestroyWindow(video);
    video = SDL_CreateWindow("Beam PiP fixed source test", -30000, -30000, 960, 540, SDL_WINDOW_HIDDEN | SDL_WINDOW_BORDERLESS);
    assert(video);
    auto child = BeamPipWindow::attach(video, token); assert(child && !child->isOwner() && owner->ready());
    pump(); SDL_Delay(100); pump();
    assert(!(GetWindowLongPtrW(native(video), GWL_STYLE) & (WS_MAXIMIZE | WS_MINIMIZE)));
    HWND pane = FindWindowW(L"BeamIndependentPipPane1", L"Beam · мини-экран");
    assert(pane && GetParent(pane) == native(main));
    assert(!GetParent(native(video))); // No foreign-process parent or attached input queues.
    owner->setVisible(false); assert(!(GetWindowLongPtrW(pane, GWL_STYLE) & WS_VISIBLE));
    owner->setVisible(true); assert(!(GetWindowLongPtrW(pane, GWL_STYLE) & WS_VISIBLE)); // Keep startup hidden.
    assert(!(GetWindowLongPtrW(native(video), GWL_STYLE) & WS_CHILD));
    assert(GetWindowLongPtrW(native(video), GWL_EXSTYLE) & WS_EX_NOACTIVATE);
    assert(GetWindowLongPtrW(native(video), GWL_EXSTYLE) & WS_EX_TOOLWINDOW);
    assert(!(GetWindowLongPtrW(native(video), GWL_EXSTYLE) & WS_EX_APPWINDOW));
    assert(GetWindowLongPtrW(pane, GWL_EXSTYLE) & WS_EX_TOOLWINDOW);
    RECT sourceBounds{}; GetWindowRect(native(video), &sourceBounds);
    // Prove that the live compositor surface is actually visible, including alpha.
    auto mainRenderer = SDL_CreateRenderer(main, -1, SDL_RENDERER_SOFTWARE); assert(mainRenderer);
    auto videoRenderer = SDL_CreateRenderer(video, -1, SDL_RENDERER_SOFTWARE); assert(videoRenderer);
    SDL_SetRenderDrawColor(mainRenderer, 0, 0, 0, 255); SDL_RenderClear(mainRenderer); SDL_RenderPresent(mainRenderer);
    SDL_SetRenderDrawColor(videoRenderer, 200, 30, 60, 255); SDL_RenderClear(videoRenderer); SDL_RenderPresent(videoRenderer);
    SDL_ShowWindow(main);
    SDL_SetWindowAlwaysOnTop(main, SDL_TRUE);
    SetWindowPos(native(main), HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    SetWindowPos(pane, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    for (int i = 0; i < 30; ++i) { pump(); owner->poll(); child->poll();
        SDL_RenderClear(mainRenderer); SDL_RenderPresent(mainRenderer);
        SDL_RenderClear(videoRenderer); SDL_RenderPresent(videoRenderer);
        DwmFlush(); SDL_Delay(10); }
    std::cout << "Preview visible: " << IsWindowVisible(pane) << " foreground-owned: " << (GetForegroundWindow()==native(main)) << std::endl;
    assert(IsWindowVisible(pane));
    RECT pixels{}; GetWindowRect(pane, &pixels);
    HDC desktop = GetDC(nullptr);
    COLORREF color = GetPixel(desktop, (pixels.left+pixels.right)/2, (pixels.top+pixels.bottom)/2);
    ReleaseDC(nullptr, desktop);
    std::cout << "Compositor preview RGB: " << int(GetRValue(color)) << ',' << int(GetGValue(color)) << ',' << int(GetBValue(color)) << std::endl;
    if (!SDL_getenv("BEAM_PIP_TEST_NO_DESKTOP_SAMPLE"))
        assert(GetRValue(color) > 90 && GetGValue(color) < 80 && GetBValue(color) < 100);
    else std::cout << "Desktop colour sample skipped: covered desktop; native lifecycle still tested\n";
    SDL_DestroyRenderer(videoRenderer); SDL_DestroyRenderer(mainRenderer);
    SDL_HideWindow(main); owner->poll();
    child->publishScreen(2); assert(owner->screen() == 2);
    click(*child); auto u = owner->poll(); assert(u.swap && u.focus); assert(!owner->poll().swap);
    auto serial = owner->switchScreen(1); u = child->poll(); assert(u.commandApp == 1 && u.commandSerial == serial);
    assert(!child->poll().commandSerial); child->acknowledge(serial, false);
    u = owner->poll(); assert(u.ackSerial == serial && !u.ackSuccess);
    serial = owner->switchScreen(3); u = child->poll(); assert(u.commandApp == 3);
    child->acknowledge(serial, true); assert(owner->poll().ackSuccess);

    // Dragging docks to all four owner corners; a rounded native region clips video too.
    HRGN region = CreateRectRgn(0, 0, 0, 0); assert(GetWindowRgn(pane, region) != ERROR);
    RECT bounds{}; GetClientRect(pane, &bounds);
    assert(!PtInRegion(region, 0, 0) && PtInRegion(region, bounds.right/2, bounds.bottom/2)); DeleteObject(region);
    RECT before{}, after{}, client{};
    const int scale = GetDpiForWindow(native(main));
    const int margin = 16*scale/96;
    auto settle = [&]() { for (int i = 0; i < 45; ++i) { pump(); owner->poll(); child->poll(); SDL_Delay(5); } };
    for (int corner = 0; corner < 4; ++corner) {
        GetWindowRect(pane, &before); POINT position{before.left, before.top}; ScreenToClient(native(main), &position);
        const bool left = corner == 0 || corner == 2, top = corner < 2;
        const int desiredX = left ? margin : 900-(before.right-before.left)-margin;
        const int desiredY = top ? margin : 600-(before.bottom-before.top)-margin;
        SendMessageW(pane, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(30, 40));
        SendMessageW(pane, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(30+desiredX-position.x, 40+desiredY-position.y));
        SendMessageW(pane, WM_LBUTTONUP, 0, 0); settle();
        GetWindowRect(pane, &after); POINT docked{after.left, after.top}; ScreenToClient(native(main), &docked);
        assert(docked.x == desiredX && docked.y == desiredY);
        before = after;
        GetClientRect(pane, &client);
        const int x = left ? 5 : client.right-5, y = top ? 5 : client.bottom-5;
        // Pull each corner inward; the opposite corner stays fixed throughout the gesture.
        SendMessageW(pane, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
        SendMessageW(pane, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(x+(left ? 24 : -24), y+(top ? 14 : -14)));
        GetWindowRect(pane, &after);
        assert(after.right-after.left < before.right-before.left);
        assert((left ? after.right : after.left) == (left ? before.right : before.left));
        assert((top ? after.bottom : after.top) == (top ? before.bottom : before.top));
        SendMessageW(pane, WM_LBUTTONUP, 0, 0); settle();
    }
    // An edge away from its corners moves/docks instead of resizing.
    GetClientRect(pane, &client);
    SendMessageW(pane, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(client.right-5, client.bottom/2));
    SendMessageW(pane, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(client.right+25, client.bottom/2-40));
    GetClientRect(pane, &after); assert(after.right == client.right && after.bottom == client.bottom);
    SendMessageW(pane, WM_LBUTTONUP, 0, 0); settle();
    // Continuous gesture stress: never resize another process from this window proc.
    for (int i = 0; i < 300; ++i) {
        GetClientRect(pane, &client);
        SendMessageW(pane, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(client.right-2, client.bottom-2));
        SendMessageW(pane, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(client.right+(i%2 ? -12 : 12), client.bottom+(i%2 ? -8 : 8)));
        SendMessageW(pane, WM_LBUTTONUP, 0, 0);
        owner->poll(); child->poll(); pump();
    }
    SDL_Delay(110); child->poll();
    RECT body{}, frame{}; GetWindowRect(native(video), &body); GetWindowRect(pane, &frame);
    assert(EqualRect(&body, &sourceBounds)); // Resize affects only compositor destination, never decoder viewport.
    BYTE opacity = 0; DWORD flags = 0;
    assert(GetLayeredWindowAttributes(pane, nullptr, &opacity, &flags));
    assert(opacity >= 184 && opacity <= 255 && (flags & LWA_ALPHA));
    SDL_ShowWindow(main); pump(); owner->poll();
    GetClientRect(pane, &client);
    SendMessageW(pane, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(client.right-2, client.bottom-2));
    for (int i = 0; i < 8; ++i) { owner->poll(); child->poll(); }
    assert(GetLayeredWindowAttributes(pane, nullptr, &opacity, &flags) && opacity == 255);
    SendMessageW(pane, WM_LBUTTONUP, 0, 0);
    owner->setVisible(false);
    for (int i = 0; i < 8; ++i) { owner->poll(); child->poll(); }
    assert(GetLayeredWindowAttributes(pane, nullptr, &opacity, &flags) && opacity == 184);
    owner->setVisible(false); child->poll(); assert(!IsWindowVisible(pane));
    SDL_SetWindowSize(main, 320, 240); pump(); owner->poll();
    GetWindowRect(pane, &after); POINT p{after.left, after.top}; ScreenToClient(native(main), &p);
    assert(p.x >= 0 && p.y >= 0 && p.x+after.right-after.left <= 320 && p.y+after.bottom-after.top <= 240);
    // The preview follows the session window without poll(): during a title-bar drag Windows
    // runs its own modal loop that only dispatches Win32 messages, and Session's loop is paused.
    SDL_SetWindowSize(main, 900, 600); pump(); settle();
    RECT ownerStart{}, paneStart{}; GetWindowRect(native(main), &ownerStart); GetWindowRect(pane, &paneStart);
    for (int step = 1; step <= 40; ++step) {
        SetWindowPos(native(main), nullptr, ownerStart.left+step*9, ownerStart.top+step*6, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        pumpNative();
        RECT ownerNow{}, paneNow{}; GetWindowRect(native(main), &ownerNow); GetWindowRect(pane, &paneNow);
        assert(paneNow.left-ownerNow.left == paneStart.left-ownerStart.left);
        assert(paneNow.top-ownerNow.top == paneStart.top-ownerStart.top);
        assert(paneNow.right-paneNow.left == paneStart.right-paneStart.left);
    }
    // A frame resize keeps it docked inside the client area at once, too.
    SetWindowPos(native(main), nullptr, 0, 0, 640, 420, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    pumpNative();
    RECT inner{}; GetClientRect(native(main), &inner); GetWindowRect(pane, &after);
    POINT q{after.left, after.top}; ScreenToClient(native(main), &q);
    assert(q.x >= 0 && q.y >= 0 && q.x+after.right-after.left <= inner.right && q.y+after.bottom-after.top <= inner.bottom);
    SDL_SetWindowPosition(main, ownerStart.left, ownerStart.top); SDL_SetWindowSize(main, 320, 240);
    pump(); owner->poll();
    std::cout << "PiP follows the session window during moves and frame resizes without poll()\n";
    // Touch-synthesized SDL mouse gestures work too; no gesture reaches remote input.
    SDL_Event e{}; e.type = SDL_MOUSEBUTTONDOWN; e.button.button = SDL_BUTTON_LEFT; e.button.x = 20; e.button.y = 20;
    child->handleEvent(e); e.type = SDL_MOUSEMOTION; e.motion.x = 80; e.motion.y = 70; child->handleEvent(e);
    e.type = SDL_MOUSEBUTTONUP; e.button.button = SDL_BUTTON_LEFT; child->handleEvent(e);
    assert(!owner->poll().swap);
    e.type = SDL_KEYDOWN; assert(child->handleEvent(e));
    e.type = SDL_CONTROLLERBUTTONDOWN; assert(child->handleEvent(e));
    e.type = SDL_WINDOWEVENT; assert(!child->handleEvent(e));

    // Releasing a drag outside the owner restores the same helper as a separate window.
    GetClientRect(pane, &client);
    RECT mainArea{}; GetClientRect(native(main), &mainArea);
    POINT drop{mainArea.right+margin*3, mainArea.bottom/2}; ClientToScreen(native(main), &drop);
    SendMessageW(pane, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(client.right/2, client.bottom/2));
    POINT pointer = drop; ScreenToClient(pane, &pointer);
    SendMessageW(pane, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(pointer.x, pointer.y));
    pointer = drop; ScreenToClient(pane, &pointer);
    SendMessageW(pane, WM_LBUTTONUP, 0, MAKELPARAM(pointer.x, pointer.y));
    const auto dropped = owner->poll();
    assert(!dropped.swap && dropped.drop && dropped.drop->x == drop.x && dropped.drop->y == drop.y);
    owner->detach(dropped.drop);
    assert(child->poll().detached); assert(!GetParent(native(video)));
    assert(!(GetWindowLongPtrW(native(video), GWL_STYLE) & WS_CHILD)); assert(owner->poll().detached);
    const auto restoredStyle = GetWindowLongPtrW(native(video), GWL_STYLE);
    std::cout << "Detached native style: " << std::hex << restoredStyle << std::dec << std::endl;
    assert((restoredStyle & WS_OVERLAPPEDWINDOW) == WS_OVERLAPPEDWINDOW);
    assert(!(GetWindowLongPtrW(native(video), GWL_EXSTYLE) & (WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_LAYERED)));
    assert(!SDL_GetRelativeMouseMode());
    // A detached mailbox must never re-centre the window or eat desktop input.
    GetWindowRect(native(video), &before);
    SetWindowPos(native(video), nullptr, before.left+23, before.top+31, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    for (int i = 0; i < 100; ++i) { child->poll(); owner->poll(); pump(); }
    GetWindowRect(native(video), &after); assert(after.left == before.left+23 && after.top == before.top+31);
    e.type = SDL_MOUSEBUTTONDOWN; assert(!child->handleEvent(e));
    child.reset(); owner.reset(); assert(IsWindow(native(video)));
    assert((GetWindowLongPtrW(native(main), GWL_STYLE) & WS_CLIPCHILDREN) == (mainStyle & WS_CLIPCHILDREN));
    owner = BeamPipWindow::create(main, token); assert(owner);
    child = BeamPipWindow::attach(video, token); assert(child);
    owner->close(); assert(child->poll().ended); child.reset(); owner.reset();
    SDL_DestroyWindow(video); SDL_DestroyWindow(main); SDL_Quit();
    std::cout << "PiP native UI: rounded popup, opacity, IPC, four docks/corner handles, resize stress, drag outside and close PASS\n";
}
