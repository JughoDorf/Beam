#define SDL_MAIN_HANDLED
#include "streaming/beambar.h"
#include "streaming/video/overlaymanager.h"
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <cstdio>
#include <cstdlib>

// Responsiveness of the in-session Beam menu: the closed launcher never loads fonts and is
// cached by size/hover; the open menu (with a side panel) renders well within a frame.
static int fontReads = 0;
QByteArray Overlay::OverlayManager::readUiFontData() {
    ++fontReads;
    QFile file("C:/Windows/Fonts/seguisb.ttf");
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}
static void require(bool ok, const char* reason) { if (!ok) { std::fprintf(stderr, "FAIL: %s\n", reason); std::exit(1); } }

static QVector<BeamBar::Button> menu()
{
    QVector<BeamBar::Button> buttons;
    const char* rows[] = {"Скрыть кнопку", "На весь экран", "Звук [вкл]", "Экраны", "BeamPiP", "Только просмотр", "Статистика", "Отключиться"};
    for (int i = 0; i < 8; ++i) {
        BeamBar::Button b; b.label = QString::fromUtf8(rows[i]); b.icon = BeamBar::IconHide + i; b.action = -100 - i;
        b.submenu = i == 3 || i == 4; b.open = i == 3; b.shortcut = i % 2 ? "Ctrl+Alt+Shift+X" : QString();
        b.danger = i == 7; b.separator = i == 7; b.active = i == 5;
        buttons.append(b);
    }
    for (int i = 0; i < 4; ++i) {
        BeamBar::Button b; b.label = QString("Экран %1").arg(i + 1); b.icon = BeamBar::IconScreen; b.panel = 1; b.action = 10 + i;
        b.shortcut = QString("Ctrl+Alt+Shift+F%1").arg(i + 1); b.active = i == 0;
        buttons.append(b);
    }
    return buttons;
}

int main(int argc, char** argv) {
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    BeamBar bar;
    require(fontReads == 0, "launcher construction does not load the menu font");
    SDL_Surface* surface = bar.renderLauncher(48, false);
    require(surface && fontReads == 0 && bar.launcherUnchanged(48, -1), "launcher is font-free and reusable");
    require(bar.launcherUnchanged(48, 9), "non-hover states share the same opacity");
    require(!bar.launcherUnchanged(48, 0) && !bar.launcherUnchanged(72, -1), "hover and DPI change require update");
    SDL_FreeSurface(surface);
    auto buttons = menu();
    int row = 0; SDL_Point origin{}; SDL_Rect tile{};
    surface = bar.renderMenu(buttons, 3, 1, 1920, 1440, {12, 12}, 48, "1920 × 1080 · 120 FPS", "Ctrl+Alt+Shift+B", row, origin, tile);
    require(surface && fontReads == 1 && !bar.launcherUnchanged(48, -1), "menu invalidates launcher and loads the font once");
    SDL_FreeSurface(surface);
    for (float scale : {1.0f, 1.5f, 2.0f, 3.0f}) {
        qint64 menuNs = 0, launcherNs = 0;
        const int launcher = BeamBar::launcherSize(scale, 1920, 1440);
        for (int iteration = 0; iteration < 60; ++iteration) {
            QElapsedTimer timer; timer.start();
            surface = bar.renderMenu(buttons, iteration % buttons.size(), scale, 1920, 1440, {12, 12}, launcher,
                                     "1920 × 1080 · 120 FPS", "Ctrl+Alt+Shift+B", row, origin, tile);
            menuNs += timer.nsecsElapsed(); require(surface, "menu renders"); SDL_FreeSurface(surface);
            timer.restart();
            surface = bar.renderLauncher(launcher, iteration % 2);
            launcherNs += timer.nsecsElapsed(); require(surface, "launcher renders"); SDL_FreeSurface(surface);
        }
        const double menuMs = menuNs / 60e6, launcherMs = launcherNs / 60e6;
        std::printf("BENCH scale %.1f: open menu %.3f ms/render, launcher %.3f ms/render\n", scale, menuMs, launcherMs);
        require(menuMs < 12.0, "an open menu redraw (hover) stays within a frame at 60 Hz");
        require(launcherMs < 3.0, "the launcher redraw is cheap");
    }
    require(fontReads == 1, "the font is read once per process");
    std::puts("PASS launcher font-free and cached; open menu and side panel redraw within a frame at 100-300% DPI");
}
