#define SDL_MAIN_HANDLED
#include "streaming/beambar.h"
#include "streaming/beamoverlayinput.h"
#include "streaming/beamoverlaydrag.h"
#include "streaming/video/overlaymanager.h"
#include <QFile>
#include <QGuiApplication>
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

static bool overlaps(const SDL_Rect& a, const SDL_Rect& b)
{
    return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
}

// The production menu in its Parsec-like layout: root rows, and a side panel of screens.
static QVector<BeamBar::Button> menu(bool side)
{
    QVector<BeamBar::Button> buttons;
    auto add = [&](int action, const char* label, int icon, int panel = 0) -> BeamBar::Button& {
        BeamBar::Button b; b.action = action; b.label = QString::fromUtf8(label); b.icon = icon; b.panel = panel;
        buttons.append(b); return buttons.last();
    };
    add(BeamBar::ActionHide, "Скрыть кнопку", BeamBar::IconHide);
    add(BeamBar::ActionFullscreen, "На весь экран", BeamBar::IconFullscreen).shortcut = "Ctrl+Alt+Shift+X";
    add(BeamBar::ActionAudio, "Звук [вкл]", BeamBar::IconSound);
    auto& screens = add(BeamBar::ActionDisplaysMenu, "Экраны", BeamBar::IconScreens);
    screens.submenu = true; screens.open = side;
    auto& pip = add(BeamBar::ActionPipMenu, "BeamPiP", BeamBar::IconPip); pip.submenu = true; pip.enabled = false;
    auto& view = add(BeamBar::ActionToggleMode, "Только просмотр", BeamBar::IconViewOnly);
    view.active = true; view.shortcut = "Ctrl+Alt+Shift+O";
    add(BeamBar::ActionStats, "Статистика", BeamBar::IconStats).shortcut = "Ctrl+Alt+Shift+S";
    auto& off = add(BeamBar::ActionDisconnect, "Отключиться", BeamBar::IconDisconnect);
    off.danger = true; off.separator = true;
    if (side) {
        auto& one = add(101, "Экран 1", BeamBar::IconScreen, 1); one.active = true; one.shortcut = "Ctrl+Alt+Shift+F1";
        add(102, "Экран 2", BeamBar::IconScreen, 1).shortcut = "Ctrl+Alt+Shift+F2";
        add(103, "Виртуальный экран", BeamBar::IconVirtualScreen, 1);
        auto& window = add(BeamBar::ActionWindowMenu, "Открыть в отдельном окне", BeamBar::IconWindow, 1);
        window.submenu = true; window.separator = true;
    }
    return buttons;
}

int main(int argc, char** argv)
{
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    BeamBar bar;
    for (const auto size : {QSize(480,360), QSize(900,600), QSize(1920,1080)}) {
        for (int position = 0; position < 6; ++position) {
            QVector<BeamBar::Button> buttons;
            const auto add = [&](const char* label, int icon) {
                BeamBar::Button button; button.label = QString::fromUtf8(label); button.icon = icon;
                buttons.append(button);
            };
            add("Экраны", BeamBar::IconScreens); buttons.last().submenu = true;
            add("BeamPiP", BeamBar::IconPip); buttons.last().enabled = false;
            add("На весь экран", BeamBar::IconFullscreen);
            add("Звук", BeamBar::IconSound); buttons.last().active = true;
            add("Только просмотр", BeamBar::IconControl);
            add("Диагностика", BeamBar::IconStats); buttons.last().submenu = true;
            add("Рисование", BeamBar::IconPen);
            add("Оверлей", BeamBar::IconSettings); buttons.last().submenu = true;
            add("Отключиться", BeamBar::IconDisconnect); buttons.last().danger = true; buttons.last().separator = true;
            BeamBar::Button slider; slider.action = BeamBar::ActionVolume; slider.label = "Громкость: 50%"; slider.sliderValue = 50;
            buttons.append(slider);
            BeamBar::Button mute; mute.label = "Выключить звук"; mute.icon = BeamBar::IconSoundOff;
            buttons.append(mute);
            int scroll = 0; SDL_Point origin{}; SDL_Rect body{}, popup{};
            auto* panel = bar.renderCompact(buttons, 9, 9, 3, 1.5f, size.width(), size.height(), false, scroll, origin, body, popup,
                                             .9f, position, true, 100, 30);
            require(panel && buttons[9].rect.h > 0 && buttons[10].rect.h > 0, "volume slider and mute fit beside compact panel");
            require(body.w > 0 && popup.w > 0 && !overlaps(body, popup), "compact body and popup have separate input bounds");
            require(buttons[0].rect.x > body.x + buttons[0].rect.w, "logo has a dedicated slot left of the buttons");
            require(BeamBar::hitTest(buttons, body.x + buttons[0].rect.w/2, body.y + body.h/2) == -1,
                    "logo does not trigger a button action");
            for (int i = 0; i < buttons.size(); ++i) {
                const auto& r = buttons[i].rect;
                require(origin.x+r.x >= 0 && origin.y+r.y >= 0 && origin.x+r.x+r.w <= size.width() && origin.y+r.y+r.h <= size.height(),
                        "compact controls stay inside the session window at every position");
                for (int j = i+1; j < buttons.size(); ++j) require(!overlaps(r, buttons[j].rect), "volume controls do not overlap other actions");
                require(BeamBar::hitTest(buttons, r.x+r.w/2, r.y+r.h/2) == i, "compact controls hit-test at their rendered location");
            }
            if (size.width() == 900 && position == 1) {
                const QImage image((const uchar*)panel->pixels, panel->w, panel->h, panel->pitch, QImage::Format_ARGB32);
                require(image.save("compact-volume.png"), "volume panel screenshot saved");
            }
            SDL_FreeSurface(panel);
        }
    }
    int layouts = 0, sideLayouts = 0;
    for (const auto size : {QSize(1280, 800), QSize(900, 600), QSize(640, 480), QSize(320, 220)}) {
        for (float scale : {1.0f, 1.5f, 2.0f, 3.0f}) {
            const int buttonSize = BeamBar::launcherSize(scale, size.width(), size.height());
            const int gap = BeamOverlayDrag::margin(buttonSize);
            for (const SDL_Point launcher : {SDL_Point{gap, gap}, SDL_Point{size.width() - buttonSize - gap, size.height() - buttonSize - gap}}) {
                for (bool wantSide : {false, true}) {
                    const bool side = wantSide && BeamBar::sidePanelFits(scale, size.width(), size.height(), launcher, buttonSize, 4);
                    auto buttons = menu(side);
                    bool reachedLast = false;
                    for (int offset = 0; offset < buttons.size(); ++offset) {
                        int row = offset; SDL_Point origin{}; SDL_Rect tile{};
                        SDL_Surface* surface = bar.renderMenu(buttons, 3, scale, size.width(), size.height(), launcher,
                            buttonSize, "1280 × 720 · 120 FPS", "Ctrl+Alt+Shift+B", row, origin, tile);
                        require(surface != nullptr, "menu renders with Cyrillic");
                        require(origin.x >= 0 && origin.y >= 0 && origin.x + surface->w <= size.width() &&
                                origin.y + surface->h <= size.height(), "menu fits window");
                        // Only tiny windows may cover the launcher with the menu (then tile is empty).
                        require(tile.w == 0 || (origin.x + tile.x == launcher.x && origin.y + tile.y == launcher.y &&
                                tile.w == buttonSize && tile.h == buttonSize), "launcher tile stays where it was");
                        require(tile.w || size != QSize(1280, 800) || scale > 2, "menu opens beside the launcher");
                        for (int i = 0; i < buttons.size(); ++i) {
                            const auto rect = buttons[i].rect;
                            if (!rect.h) { require(!side || buttons[i].panel == 0, "side panel rows are all visible"); continue; }
                            require(rect.x >= 0 && rect.y >= 0 && rect.x + rect.w <= surface->w && rect.y + rect.h <= surface->h,
                                    "rows stay inside the surface");
                            require(!tile.w || !overlaps(rect, tile), "rows never cover the launcher tile");
                            for (int j = 0; j < i; ++j)
                                if (buttons[j].rect.h) require(!overlaps(rect, buttons[j].rect), "rows do not overlap");
                            require(BeamBar::hitTest(buttons, rect.x + rect.w / 2, rect.y + rect.h / 2) == i, "visible row is clickable");
                            reachedLast |= buttons[i].action == BeamBar::ActionDisconnect;
                        }
                        if (tile.w) require(BeamBar::hitTest(buttons, tile.x + tile.w / 2, tile.y + tile.h / 2) == -1, "tile is not a menu row");
                        if (side) {
                            const auto& screens = buttons[3].rect;
                            const auto& first = buttons[8].rect;
                            require(first.x >= screens.x + screens.w || first.x + first.w <= screens.x, "side panel is beside the menu");
                        }
                        if (size == QSize(1280, 800) && scale == 1 && offset == 0) {
                            QImage image((const uchar*)surface->pixels, surface->w, surface->h, surface->pitch, QImage::Format_ARGB32);
                            const char* name = launcher.x == gap ? (side ? "overlay-menu-side.png" : "overlay-menu.png")
                                                                 : (side ? "overlay-menu-left-side.png" : "overlay-menu-left.png");
                            require(image.save(name), "save real menu render");
                        }
                        if (size == QSize(1280, 800) && scale == 1.5f && offset == 0 && side && launcher.x == 12) {
                            QImage image((const uchar*)surface->pixels, surface->w, surface->h, surface->pitch, QImage::Format_ARGB32);
                            require(image.save("overlay-menu-side-150.png"), "save 150% menu render");
                        }
                        SDL_FreeSurface(surface);
                        ++layouts; sideLayouts += side;
                    }
                    require(reachedLast, "disconnect remains reachable at every size and DPI");
                }
            }
        }
    }
    require(sideLayouts > 0, "side panels are exercised");
    require(!BeamBar::sidePanelFits(1, 320, 220, {12, 12}, 44, 4), "tiny windows fall back to one panel");

    SDL_Surface* surface = bar.renderLauncher(48, false);
    require(surface && surface->w == 48 && surface->h == 48, "launcher matches Android default size");
    QImage image((const uchar*)surface->pixels, surface->w, surface->h, surface->pitch, QImage::Format_ARGB32);
    const QRgb body = image.pixel(5, image.height() / 2);
    require(qRed(body) > 240 && qGreen(body) > 240 && qBlue(body) > 240, "launcher is a white tile");
    require(qAlpha(body) >= 195 && qAlpha(body) <= 210, "launcher is slightly translucent at rest");
    require(qAlpha(image.pixel(0, 0)) == 0, "rounded tile keeps transparent corners");
    require(bar.launcherUnchanged(48, -1) && !bar.launcherUnchanged(48, 0), "launcher cache follows hover");
    require(image.save("overlay-button.png"), "save launcher render");
    SDL_FreeSurface(surface);
    surface = bar.renderLauncher(48, true);
    QImage hovered((const uchar*)surface->pixels, surface->w, surface->h, surface->pitch, QImage::Format_ARGB32);
    require(qAlpha(hovered.pixel(5, hovered.height() / 2)) == 255, "hovered launcher is opaque");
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
    std::printf("OVERLAY TESTS PASS: %d menu layouts (%d with a side panel) at 4 sizes x 4 DPI, both sides of the launcher; "
                "rows inside, clickable, no overlap, tile kept; launcher tile/alpha; drag and gesture ownership\n", layouts, sideLayouts);
}
