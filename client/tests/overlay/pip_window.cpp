#define SDL_MAIN_HANDLED
#include "../../app/streaming/pipwindow.h"
#include <SDL_syswm.h>
#include <windows.h>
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
void click(BeamPipWindow& child)
{
    SDL_Event e{}; e.type = SDL_MOUSEBUTTONDOWN; e.button.button = SDL_BUTTON_LEFT; e.button.x = 30; e.button.y = 30;
    assert(child.handleEvent(e)); e.type = SDL_MOUSEBUTTONUP; assert(child.handleEvent(e));
}
int main()
{
    SDL_SetMainReady(); assert(SDL_Init(SDL_INIT_VIDEO) == 0);
    auto main = SDL_CreateWindow("Beam PiP owned UI test", 0, 0, 900, 600, SDL_WINDOW_HIDDEN | SDL_WINDOW_RESIZABLE);
    auto video = SDL_CreateWindow("Beam PiP owned video test", 0, 0, 960, 540, SDL_WINDOW_HIDDEN | SDL_WINDOW_RESIZABLE);
    assert(main && video);
    std::string token(32, 'a'); // Synthetic mailbox name, unique to this test process.
    for (unsigned i = 0; i < 8; ++i) token[i] = "0123456789abcdef"[(GetCurrentProcessId() >> (4*i)) & 15];
    assert(!BeamPipWindow::validToken("../bad"));
    assert(!BeamPipWindow::attach(video, token));
    const auto mainStyle = GetWindowLongPtrW(native(main), GWL_STYLE);
    auto owner = BeamPipWindow::create(main, token); assert(owner && owner->isOwner() && !owner->ready());
    assert(!BeamPipWindow::create(main, token)); // Never attach to someone else's mapping.
    SDL_MaximizeWindow(video);
    auto child = BeamPipWindow::attach(video, token); assert(child && !child->isOwner() && owner->ready());
    assert(!(GetWindowLongPtrW(native(video), GWL_STYLE) & (WS_MAXIMIZE | WS_MINIMIZE)));
    HWND pane = GetParent(native(video)); assert(pane && GetParent(pane) == native(main));
    owner->setVisible(false); assert(!(GetWindowLongPtrW(pane, GWL_STYLE) & WS_VISIBLE));
    owner->setVisible(true); assert(GetWindowLongPtrW(pane, GWL_STYLE) & WS_VISIBLE);
    assert(GetWindowLongPtrW(native(video), GWL_STYLE) & WS_CHILD);
    child->publishScreen(2); assert(owner->screen() == 2);
    click(*child); auto u = owner->poll(); assert(u.swap && u.focus); assert(!owner->poll().swap);
    auto serial = owner->switchScreen(1); u = child->poll(); assert(u.commandApp == 1 && u.commandSerial == serial);
    assert(!child->poll().commandSerial); child->acknowledge(serial, false);
    u = owner->poll(); assert(u.ackSerial == serial && !u.ackSuccess);
    serial = owner->switchScreen(3); u = child->poll(); assert(u.commandApp == 3);
    child->acknowledge(serial, true); assert(owner->poll().ackSuccess);

    // Header dragging and corner resizing use only messages to owned hidden HWNDs.
    RECT before{}; GetWindowRect(pane, &before);
    SendMessageW(pane, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(30, 12));
    SendMessageW(pane, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(10, 52));
    SendMessageW(pane, WM_LBUTTONUP, 0, MAKELPARAM(10, 52));
    RECT after{}; GetWindowRect(pane, &after); assert(after.left == before.left-20 && after.top == before.top+40);
    RECT client{}; GetClientRect(pane, &client);
    SendMessageW(pane, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(client.right-2, client.bottom-2));
    SendMessageW(pane, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(client.right+38, client.bottom+28));
    SendMessageW(pane, WM_LBUTTONUP, 0, 0);
    GetClientRect(pane, &after); assert(after.right > client.right && after.bottom > client.bottom);
    SDL_SetWindowSize(main, 320, 240); pump(); owner->poll();
    GetWindowRect(pane, &after); POINT p{after.left, after.top}; ScreenToClient(native(main), &p);
    assert(p.x >= 0 && p.y >= 0 && p.x+after.right-after.left <= 320 && p.y+after.bottom-after.top <= 240);
    // Touch-synthesized SDL mouse gestures work too; no gesture reaches remote input.
    SDL_Event e{}; e.type = SDL_MOUSEBUTTONDOWN; e.button.button = SDL_BUTTON_LEFT; e.button.x = 20; e.button.y = 20;
    child->handleEvent(e); e.type = SDL_MOUSEMOTION; e.motion.x = 80; e.motion.y = 70; child->handleEvent(e);
    e.type = SDL_MOUSEBUTTONUP; e.button.button = SDL_BUTTON_LEFT; child->handleEvent(e);
    assert(!owner->poll().swap);
    e.type = SDL_KEYDOWN; assert(child->handleEvent(e));
    e.type = SDL_CONTROLLERBUTTONDOWN; assert(child->handleEvent(e));
    e.type = SDL_WINDOWEVENT; assert(!child->handleEvent(e));

    owner->detach(); assert(child->poll().detached); assert(!GetParent(native(video)));
    assert(!(GetWindowLongPtrW(native(video), GWL_STYLE) & WS_CHILD)); assert(owner->poll().detached);
    child.reset(); owner.reset(); assert(IsWindow(native(video)));
    assert((GetWindowLongPtrW(native(main), GWL_STYLE) & WS_CLIPCHILDREN) == (mainStyle & WS_CLIPCHILDREN));
    owner = BeamPipWindow::create(main, token); assert(owner);
    child = BeamPipWindow::attach(video, token); assert(child);
    owner->close(); assert(child->poll().ended); child.reset(); owner.reset();
    SDL_DestroyWindow(video); SDL_DestroyWindow(main); SDL_Quit();
    std::cout << "PiP native UI: embedding, IPC, click, drag, resize, detach and close PASS\n";
}
