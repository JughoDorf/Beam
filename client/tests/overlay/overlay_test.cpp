#define SDL_MAIN_HANDLED
#include "streaming/beambar.h"
#include "streaming/beamoverlayinput.h"
#include "streaming/beamoverlaydrag.h"
#include "streaming/video/overlaymanager.h"
#include <QCoreApplication>
#include <QFile>
#include <QImage>
#include <QStandardPaths>
#include <cstdio>
#include <cstdlib>

// Only the font supplier is substituted; rendering/layout/input gate are the
// production sources. No SDL window, input sender or network connection exists.
QByteArray Overlay::OverlayManager::readUiFontData()
{
    for (const QString& dir : QStandardPaths::standardLocations(QStandardPaths::FontsLocation)) {
        QFile file(dir + "/seguisb.ttf");
        if (file.open(QIODevice::ReadOnly)) return file.readAll();
    }
    return {};
}

void require(bool ok, const char* message)
{
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    BeamBar bar;
    QVector<BeamBar::Button> buttons;
    QStringList labels = {"Вернуться к экрану · Esc", "Экран 1", "Экран 2",
        "Только просмотр · право пользователя", "На весь экран",
        "Статистика · FPS и задержка", "Выключить звук", "Скрыть кнопку Beam", "Отключиться"};
    for (int i=0; i<labels.size(); ++i) {
        BeamBar::Button b; b.action=i; b.label=labels[i]; b.active=i==1; b.enabled=i!=3;
        buttons.append(b);
    }
    for (const auto size : {QSize(900,600), QSize(640,480), QSize(320,220), QSize(64,64)}) {
        for (float scale : {1.0f,1.5f,2.0f,3.0f}) {
            bool reachedLast=false;
            for (int offset=0; offset<buttons.size(); ++offset) {
                int row=offset;
                SDL_Surface* surface=bar.render(buttons,1,scale,size.width(),size.height(),
                    "1280 × 720 · запрос 120 FPS",true,row);
                require(surface!=nullptr,"menu renders with Cyrillic");
                require(surface->w<=size.width() && surface->h<=size.height(),"menu fits window");
                int bottom=0;
                for (int i=0; i<buttons.size(); ++i) {
                    const auto rect=buttons[i].rect;
                    if (!rect.h) continue;
                    require(rect.x>=0 && rect.y>=bottom && rect.x+rect.w<=surface->w && rect.y+rect.h<=surface->h,
                        "visible targets do not overlap or exceed surface");
                    require(BeamBar::hitTest(buttons,rect.x+rect.w/2,rect.y+rect.h/2)==i,"visible target is clickable");
                    bottom=rect.y+rect.h;
                    reachedLast |= i==buttons.size()-1;
                }
                require(BeamBar::hitTest(buttons,-1,0)==-1,"outside menu is not a button");
                if (size==QSize(640,480) && scale==1 && offset==0) {
                    QImage image((const uchar*)surface->pixels,surface->w,surface->h,surface->pitch,QImage::Format_ARGB32);
                    require(image.save("overlay-menu.png"),"save real menu render");
                }
                SDL_FreeSurface(surface);
            }
            require(reachedLast,"disconnect remains reachable at every size and DPI");
        }
    }
    QVector<BeamBar::Button> launcher;
    BeamBar::Button launch; launch.action=BeamBar::ActionOpen; launch.label="Beam  +"; launcher.append(launch);
    int row=0;
    SDL_Surface* surface=bar.render(launcher,-1,1,640,480,{},false,row);
    require(surface && surface->w<120 && surface->h<60,"launcher stays compact");
    require(surface->w==surface->h,"launcher is square");
    require(surface->w==48,"launcher matches Android default size");
    QImage image((const uchar*)surface->pixels,surface->w,surface->h,surface->pitch,QImage::Format_ARGB32);
    int maxAlpha=0;
    for (int y=0;y<image.height();++y) for (int x=0;x<image.width();++x) maxAlpha=SDL_max(maxAlpha,qAlpha(image.pixel(x,y)));
    require(maxAlpha>100 && maxAlpha<200,"Beam icon is visible and translucent");
    const QRgb background=image.pixel(2,image.height()/2);
    require(qRed(background)==24 && qGreen(background)==32 && qBlue(background)==48 && qAlpha(background)==140,
        "padded square background matches Android at 55 percent opacity");
    require(qAlpha(image.pixel(0,0))==0,"rounded square keeps transparent corners");
    require(image.save("overlay-button.png"),"save launcher render");
    SDL_FreeSurface(surface);

    BeamOverlayInput gate;
    SDL_Event event={}; event.type=SDL_MOUSEBUTTONDOWN; event.button.button=SDL_BUTTON_LEFT;
    gate.remember(event);
    event.type=SDL_MOUSEBUTTONUP;
    require(gate.consumeTail(event),"closing click release cannot leak to host");
    require(!gate.consumeTail(event),"later remote mouse gesture is not suppressed");
    event={};event.type=SDL_KEYDOWN;event.key.keysym.scancode=SDL_SCANCODE_ESCAPE;
    gate.remember(event);require(gate.consumeTail(event),"held closing key repeat stays local");
    event.type=SDL_KEYUP;require(gate.consumeTail(event),"closing key release stays local");
    require(!gate.consumeTail(event),"next key gesture is independent");
    event={};event.type=SDL_FINGERDOWN;event.tfinger.fingerId=42;gate.remember(event);
    event.type=SDL_FINGERMOTION;require(gate.consumeTail(event),"closing touch motion stays local");
    event.type=SDL_FINGERUP;require(gate.consumeTail(event),"closing touch release stays local");
    require(!gate.consumeTail(event),"next touch is independent");
    event={};event.type=SDL_KEYDOWN;event.key.keysym.scancode=(SDL_Scancode)-1;
    gate.remember(event);require(!gate.consumeTail(event),"invalid scancode does not access bitset");
    BeamOverlayDrag drag;
    drag.begin(20,20);drag.move(22,22,6);
    require(drag.finish(),"small pointer jitter remains a click");
    require(drag.position.x==12 && drag.position.y==12,"click does not move launcher");
    drag.begin(20,20);drag.move(120,80,6);
    require(!drag.finish(),"drag does not open menu");
    require(drag.position.x==112 && drag.position.y==72,"drag preserves pointer offset");
    drag.position={10000,-999};drag.constrain(640,480,44);
    require(drag.position.x==596 && drag.position.y==0,"launcher remains within edges");
    drag.constrain(320,220,44);
    require(drag.position.x==276,"resize returns launcher within window");
    drag.position={600,450};
    auto pos=drag.menuPosition(640,480,340,434,44);
    require(pos.x>=0 && pos.y>=0 && pos.x+340<=640 && pos.y+434<=480,"menu opens inside window near bottom/right");
    std::puts("OVERLAY TESTS PASS: 16 size/DPI combinations; clipping, scrolling, hit targets; square/alpha; drag threshold, bounds, resize and menu placement; mouse/key/touch gesture ownership");
}
