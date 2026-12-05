#define SDL_MAIN_HANDLED
#define NOMINMAX
#include "streaming/pipwindow.h"
#include <SDL_syswm.h>
#include <windows.h>
#include <iostream>
#include <string>
#include <cassert>
#include <random>

HWND native(SDL_Window* window) {
    SDL_SysWMinfo info{}; SDL_VERSION(&info.version); assert(SDL_GetWindowWMInfo(window,&info)); return info.info.win.window;
}
bool launcherShown = false;
int taskbarWindows(DWORD processId) {
    struct Windows { DWORD pid; int count; } windows{processId,0};
    EnumWindows([](HWND hwnd,LPARAM data)->BOOL {
        auto* windows=reinterpret_cast<Windows*>(data);DWORD pid=0;GetWindowThreadProcessId(hwnd,&pid);
        if(pid!=windows->pid || !IsWindowVisible(hwnd)) return TRUE;
        const auto flags=GetWindowLongPtrW(hwnd,GWL_EXSTYLE);
        if((flags&WS_EX_APPWINDOW) || (!(flags&(WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE)) && !GetWindow(hwnd,GW_OWNER)))
            ++windows->count;
        return TRUE;
    },reinterpret_cast<LPARAM>(&windows));
    return windows.count;
}
void CALLBACK shown(HWINEVENTHOOK, DWORD, HWND hwnd, LONG object, LONG, DWORD, DWORD) {
    if (object != OBJID_WINDOW) return;
    wchar_t title[128]{}; GetWindowTextW(hwnd, title, 128);
    if (std::wstring(title) == L"Beam") launcherShown = true;
}
void pump() { SDL_Event e; while(SDL_PollEvent(&e)) {} SDL_Delay(10); }
int wmain(int argc, wchar_t** argv) {
    assert(argc==7); // exe, cwd, host UUID, title, app ID, mode (close/detach/owner-exit)
    // This harness must never load a real installed client/profile.
    wchar_t full[32768]{}; assert(GetFullPathNameW(argv[2], 32768, full, nullptr));
    std::wstring cwd(full);
    assert(_wcsnicmp(cwd.c_str(), L"C:\\Temp\\beam2-", 14) == 0);
    assert(GetFileAttributesW((cwd+L"\\portable.dat").c_str()) != INVALID_FILE_ATTRIBUTES);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    SDL_SetMainReady(); assert(SDL_Init(SDL_INIT_VIDEO)==0);
    auto main=SDL_CreateWindow("Beam PiP owned loopback test",0,0,900,600,SDL_WINDOW_RESIZABLE); assert(main);
    std::string token(32, '0'); std::random_device random;
    for (char& c : token) c = "0123456789abcdef"[random() & 15];
    auto owner=BeamPipWindow::create(main,token); assert(owner);
    std::wstring wideToken(token.begin(), token.end());
    SetEnvironmentVariableW(L"BEAM_PIP_TOKEN", wideToken.c_str());
    SetEnvironmentVariableW(L"BEAM_AUXILIARY_WINDOW",L"1"); SetEnvironmentVariableW(L"BEAM_AUXILIARY_HOST",argv[3]);
    std::wstring command=L"\""+std::wstring(argv[1])+L"\" stream \""+argv[3]+L"\" \""+argv[4]+L"\" --resolution 960x540 --fps 30 --bitrate 3000 --video-codec H.264 --display-mode windowed --view-only --no-background-gamepad --no-quit-after --no-keep-awake --no-hdr --no-yuv444 --no-vsync --no-frame-pacing";
    STARTUPINFOW si{};si.cb=sizeof(si);si.dwFlags=STARTF_USESTDHANDLES;
    si.hStdInput=GetStdHandle(STD_INPUT_HANDLE);si.hStdOutput=GetStdHandle(STD_OUTPUT_HANDLE);si.hStdError=GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi{};
    assert(CreateProcessW(argv[1],command.data(),nullptr,nullptr,TRUE,0,nullptr,argv[2],&si,&pi));
    CloseHandle(pi.hThread); owner->setProcessId(pi.dwProcessId);
    HWINEVENTHOOK hook = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW, nullptr, shown,
                                       pi.dwProcessId, 0, WINEVENT_OUTOFCONTEXT);
    assert(hook);
    bool ready=false;
    for(int i=0;i<4500;++i) {pump();auto u=owner->poll();if(u.ended)break;if(owner->ready()){ready=true;break;}}
    assert(ready && !launcherShown); UnhookWinEvent(hook);
    std::cout << "LIVE connection launcher stayed hidden" << std::endl;
    std::cout<<"LIVE attached child PID="<<pi.dwProcessId<<std::endl;
    HWND pane=FindWindowW(L"BeamIndependentPipPane1",L"Beam · мини-экран");assert(pane);
    struct Search { DWORD pid; HWND hwnd; } search{pi.dwProcessId,nullptr};
    EnumWindows([](HWND hwnd, LPARAM data)->BOOL {
        auto* s=reinterpret_cast<Search*>(data);DWORD pid=0;GetWindowThreadProcessId(hwnd,&pid);
        wchar_t cls[128]{},title[256]{};GetClassNameW(hwnd,cls,128);GetWindowTextW(hwnd,title,256);
        std::wstring name(title);
        if(pid==s->pid && std::wstring(cls)==L"SDL_app" && name.size()>7 && name.substr(name.size()-7)==L" - Beam") {s->hwnd=hwnd;return FALSE;}return TRUE;
    },reinterpret_cast<LPARAM>(&search));
    HWND child=search.hwnd;assert(child && !(GetWindowLongPtrW(child,GWL_STYLE)&WS_CHILD));
    if(HWND parent=GetParent(child)) { DWORD pid=0;GetWindowThreadProcessId(parent,&pid);assert(pid==pi.dwProcessId); }
    assert(GetWindowLongPtrW(child,GWL_EXSTYLE)&WS_EX_NOACTIVATE);
    assert(taskbarWindows(pi.dwProcessId)==0);
    assert(GetWindowLongPtrW(pane,GWL_EXSTYLE)&WS_EX_TOOLWINDOW);
    std::cout<<"LIVE preview helper and pane have no taskbar windows"<<std::endl;
    DWORD pid=0;GetWindowThreadProcessId(child,&pid);assert(pid==pi.dwProcessId);
    assert(GetParent(pane)==native(main));
    int app=_wtoi(argv[5]);
    auto serial=owner->switchScreen(app);bool ack=false;
    for(int i=0;i<1500;++i){pump();auto u=owner->poll();if(u.ackSerial==serial){assert(u.ackSuccess);ack=true;break;}}
    assert(ack); std::cout<<"LIVE valid same-monitor command acknowledged"<<std::endl;
    serial=owner->switchScreen(1);ack=false;
    for(int i=0;i<1500;++i){pump();auto u=owner->poll();if(u.ackSerial==serial){assert(!u.ackSuccess);ack=true;break;}}
    assert(ack);std::cout<<"LIVE invalid monitor command rejected"<<std::endl;
    RECT fixedSource{}; GetWindowRect(child, &fixedSource);
    PostMessageW(pane,WM_LBUTTONDOWN,MK_LBUTTON,MAKELPARAM(50,60));PostMessageW(pane,WM_LBUTTONUP,0,MAKELPARAM(50,60));
    bool clicked=false;for(int i=0;i<500;++i){pump();if(owner->poll().swap){clicked=true;break;}}assert(clicked);
    std::cout<<"LIVE video-body click delivered locally"<<std::endl;
    // Native frame gestures are sent only to the owned pane. No SendInput/global keyboard/mouse.
    RECT r{};GetClientRect(pane,&r);
    const int dpi=GetDpiForWindow(native(main)), margin=16*dpi/96;
    for(int corner=0;corner<4;++corner) {
        RECT before{};GetWindowRect(pane,&before);POINT position{before.left,before.top};ScreenToClient(native(main),&position);
        const int x=(corner==0||corner==2) ? margin : 900-(before.right-before.left)-margin;
        const int y=corner<2 ? margin : 600-(before.bottom-before.top)-margin;
        SendMessageW(pane,WM_LBUTTONDOWN,MK_LBUTTON,MAKELPARAM(30,40));
        SendMessageW(pane,WM_MOUSEMOVE,MK_LBUTTON,MAKELPARAM(30+x-position.x,40+y-position.y));
        SendMessageW(pane,WM_LBUTTONUP,0,0);
        for(int i=0;i<30;++i){pump();assert(!owner->poll().ended);}
        GetWindowRect(pane,&before);position={before.left,before.top};ScreenToClient(native(main),&position);
        assert(position.x==x&&position.y==y);
    }
    std::cout<<"LIVE video pane docked to all four owner corners"<<std::endl;
    for(int j=0;j<150;++j) {
        GetClientRect(pane,&r);
        auto started=GetTickCount();
        const int corner=j%4, direction=(j/4)%2 ? -1 : 1;
        const bool left=corner==0||corner==2, top=corner<2;
        const int x=left ? 5 : r.right-5, y=top ? 5 : r.bottom-5;
        SendMessageW(pane,WM_LBUTTONDOWN,MK_LBUTTON,MAKELPARAM(x,y));
        SendMessageW(pane,WM_MOUSEMOVE,MK_LBUTTON,MAKELPARAM(x+(left?-12:12)*direction,y+(top?-8:8)*direction));
        SendMessageW(pane,WM_LBUTTONUP,0,0);
        // WndProc must remain independent of another process's DXGI operations.
        assert(GetTickCount()-started<1000);
        pump();assert(!owner->poll().ended);
        assert(taskbarWindows(pi.dwProcessId)==0);
    }
    for(int i=0;i<800;++i){pump();assert(!owner->poll().ended);}
    DWORD_PTR response=0;
    assert(SendMessageTimeoutW(child,WM_NULL,0,0,SMTO_ABORTIFHUNG,2000,&response));
    BYTE alpha=0;DWORD flags=0;
    assert(GetLayeredWindowAttributes(pane,nullptr,&alpha,&flags) && alpha>=184);
    RECT sourceAfter{}; GetWindowRect(child, &sourceAfter); assert(EqualRect(&fixedSource, &sourceAfter));
    std::cout<<"LIVE 150 real-video gestures across all four resize corners preserved responsive helper stream, opacity="<<int(alpha)<<std::endl;
    if (!SDL_getenv("BEAM_PIP_TEST_NO_DESKTOP_SAMPLE")) {
    // Check the visible compositor output, not just successful decoding. The
    // fixture desktop must contain ordinary visible content (not a black frame).
    SetWindowPos(native(main), HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
    SDL_SetWindowAlwaysOnTop(main, SDL_TRUE);
    // The real primary stream is another topmost fixture window. Activate this
    // owned test frame so its bottom-corner pane is not covered by that stream.
    SDL_RaiseWindow(main);
    std::cout<<"LIVE raised fixture"<<std::endl;
    // Keep the explicitly supplied fixture pattern visible in the captured
    // desktop; otherwise the test's own blank window can cover the whole image.
    wchar_t patternPid[32]{};GetEnvironmentVariableW(L"BEAM_PIP_TEST_PATTERN_PID",patternPid,32);
    DWORD fixturePid=wcstoul(patternPid,nullptr,10);assert(fixturePid);
    std::cout<<"LIVE pattern PID="<<fixturePid<<std::endl;
    EnumWindows([](HWND hwnd,LPARAM data)->BOOL {
        DWORD pid=0;GetWindowThreadProcessId(hwnd,&pid);
        if(pid==static_cast<DWORD>(data)) SetWindowPos(hwnd,HWND_TOP,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
        return TRUE;
    },fixturePid);
    std::cout<<"LIVE pattern remains visible"<<std::endl;
    for(int i=0;i<100;++i){pump();owner->poll();}
    RECT pixels{};GetClientRect(pane,&pixels);POINT origin{};ClientToScreen(pane,&origin);
    if (WindowFromPoint(POINT{origin.x+pixels.right/2,origin.y+10})!=pane) {
        HWND hit=WindowFromPoint(POINT{origin.x+pixels.right/2,origin.y+10});DWORD hitPid=0;
        GetWindowThreadProcessId(hit,&hitPid);
        std::cout<<"LIVE preview occluded: hit PID="<<hitPid<<" controller PID="<<GetCurrentProcessId()<<" main="<<native(main)<<" pane="<<pane
                 <<" hit="<<hit<<" main exstyle="<<std::hex<<GetWindowLongPtrW(native(main),GWL_EXSTYLE)
                 <<" pane exstyle="<<GetWindowLongPtrW(pane,GWL_EXSTYLE)<<std::dec<<std::endl;
    }
    assert(WindowFromPoint(POINT{origin.x+pixels.right/2,origin.y+10})==pane);
    std::cout<<"LIVE sample viewport="<<pixels.right<<","<<pixels.bottom<<" origin="<<origin.x<<","<<origin.y<<std::endl;
    HDC desktop=GetDC(nullptr);assert(desktop);int low=255,high=0;
    HDC image=CreateCompatibleDC(desktop);assert(image);
    BITMAPINFO info{};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth=pixels.right;info.bmiHeader.biHeight=-pixels.bottom;
    info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
    void* buffer=nullptr;HBITMAP bitmap=CreateDIBSection(desktop,&info,DIB_RGB_COLORS,&buffer,nullptr,0);assert(bitmap&&buffer);
    HGDIOBJ previous=SelectObject(image,bitmap);
    // One GPU readback. Repeated desktop GetPixel calls stall the compositor.
    const int scale=GetDpiForWindow(native(main));
    for(int attempt=0;attempt<50 && high-low<=12;++attempt) {
      assert(BitBlt(image,0,0,pixels.right,pixels.bottom,desktop,origin.x,origin.y,SRCCOPY|CAPTUREBLT));
      GdiFlush();low=255;high=0;
      for(int y=40*scale/96;y<pixels.bottom-20*scale/96;y+=12)
        for(int x=10*scale/96;x<pixels.right-10*scale/96;x+=12) {
            COLORREF color=static_cast<COLORREF*>(buffer)[y*pixels.right+x];
            int brightness=(GetRValue(color)+GetGValue(color)+GetBValue(color))/3;
            if(brightness<low)low=brightness;if(brightness>high)high=brightness;
        }
      if(high-low<=12) for(int i=0;i<10;++i){pump();owner->poll();}
    }
    const DWORD bytes=pixels.right*pixels.bottom*4;
    BITMAPFILEHEADER fileHeader{};fileHeader.bfType=0x4d42;
    fileHeader.bfOffBits=sizeof(fileHeader)+sizeof(info.bmiHeader);fileHeader.bfSize=fileHeader.bfOffBits+bytes;
    const std::wstring snapshot=cwd+L"\\pip-visible-"+argv[6]+L".bmp";
    HANDLE file=CreateFileW(snapshot.c_str(),GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    assert(file!=INVALID_HANDLE_VALUE);DWORD written=0;
    assert(WriteFile(file,&fileHeader,sizeof(fileHeader),&written,nullptr));
    assert(WriteFile(file,&info.bmiHeader,sizeof(info.bmiHeader),&written,nullptr));
    assert(WriteFile(file,buffer,bytes,&written,nullptr));CloseHandle(file);
    SelectObject(image,previous);DeleteObject(bitmap);DeleteDC(image);ReleaseDC(nullptr,desktop);
    std::cout<<"LIVE thumbnail sample range="<<low<<".."<<high<<std::endl;
    assert(high-low>12);
    SetWindowPos(native(main), HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
    SDL_SetWindowAlwaysOnTop(main, SDL_FALSE);
    std::cout<<"LIVE hardware-decoded video visible in DWM thumbnail, contrast="<<high-low<<std::endl;
    } else std::cout<<"LIVE desktop sample skipped: covered desktop; hardware stream/lifecycle still tested"<<std::endl;
    owner->setVisible(false);for(int i=0;i<30;++i){pump();owner->poll();}
    assert(!IsWindowVisible(pane));owner->setVisible(true);
    serial=owner->switchScreen(app);ack=false;
    for(int i=0;i<1500;++i){pump();auto u=owner->poll();if(u.ackSerial==serial){assert(u.ackSuccess);ack=true;break;}}
    assert(ack);std::cout<<"LIVE screen command still works after resize stress"<<std::endl;
    const std::wstring mode=argv[6];
    if(mode==L"detach") {
        GetClientRect(pane,&r);
        RECT session{}; GetClientRect(native(main), &session);
        POINT drop{session.right+60*dpi/96,session.bottom/2}; ClientToScreen(native(main), &drop);
        SendMessageW(pane,WM_LBUTTONDOWN,MK_LBUTTON,MAKELPARAM(r.right/2,r.bottom/2));
        POINT point=drop; ScreenToClient(pane,&point);
        SendMessageW(pane,WM_MOUSEMOVE,MK_LBUTTON,MAKELPARAM(point.x,point.y));
        point=drop; ScreenToClient(pane,&point);
        SendMessageW(pane,WM_LBUTTONUP,0,MAKELPARAM(point.x,point.y));
        const auto dropped=owner->poll();
        assert(dropped.drop && dropped.drop->x==drop.x && dropped.drop->y==drop.y);
        owner->detach(dropped.drop);
        bool done=false;
        for(int i=0;i<1000;++i){pump();if(owner->poll().detached){done=true;break;}} assert(done);
        assert(!(GetWindowLongPtrW(child,GWL_STYLE)&WS_CHILD));
        BYTE opacity=255;DWORD attributes=0;
        if(GetLayeredWindowAttributes(child,nullptr,&opacity,&attributes)) assert(opacity==255);
        assert(IsWindowVisible(child));owner.reset();assert(WaitForSingleObject(pi.hProcess,0)==WAIT_TIMEOUT);
        assert(taskbarWindows(pi.dwProcessId)==1);
        std::cout<<"LIVE detached stream has one ordinary taskbar window"<<std::endl;
        std::cout<<"LIVE detached stream survives parent pane destruction"<<std::endl;
        assert(!(GetWindowLongPtrW(child,GWL_EXSTYLE)&(WS_EX_TRANSPARENT|WS_EX_NOACTIVATE)));
        RECT original{}, moved{};GetWindowRect(child,&original);
        assert(SetWindowPos(child,nullptr,original.left+35,original.top+25,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE));
        for(int i=0;i<200;++i) pump();
        GetWindowRect(child,&moved);assert(moved.left==original.left+35&&moved.top==original.top+25);
        std::cout<<"LIVE detached window moves freely and retains its position"<<std::endl;
        assert(SendMessageTimeoutW(child,WM_NULL,0,0,SMTO_ABORTIFHUNG,2000,&response));
        std::cout<<"LIVE detached renderer remains responsive"<<std::endl;
        PostMessageW(child,WM_CLOSE,0,0);
    } else if(mode==L"close") {
        owner->close();
        for(int i=0;i<400;++i){pump();if(owner->poll().ended)break;}owner.reset();
    } else {assert(mode==L"owner-exit");owner.reset();}
    assert(WaitForSingleObject(pi.hProcess,10000)==WAIT_OBJECT_0);CloseHandle(pi.hProcess);
    std::cout<<"LIVE helper exited, mode="<<(mode==L"close" ? "close" : mode==L"detach" ? "detach" : "owner-exit")<<std::endl;
    SDL_DestroyWindow(main);SDL_Quit();
}
