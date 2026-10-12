#define SDL_MAIN_HANDLED
#include "streaming/beambar.h"
#include "streaming/video/overlaymanager.h"
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <cstdio>
#include <cstdlib>
#include <cstring>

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
    const char* rows[] = {"Скрыть кнопку", "На весь экран", "Звук [вкл]", "Экраны", "BeamPiP", "Только просмотр", "Диагностика", "Отключиться"};
    for (int i = 0; i < 8; ++i) {
        BeamBar::Button b; b.label = QString::fromUtf8(rows[i]); b.icon = BeamBar::IconHide + i; b.action = -100 - i;
        b.submenu = i == 3 || i == 4 || i == 6; b.open = i == 3; b.shortcut = i % 2 ? "Ctrl+Alt+Shift+X" : QString();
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
    // The production diagnostics submenu uses the existing side/fallback layouts.
    auto diagnosticButtons = menu(); diagnosticButtons.resize(8);
    for (int i = 0; i < 8; ++i) diagnosticButtons[i].open = i == 6;
    for (int action : {BeamBar::ActionStats, BeamBar::ActionSaveDiagnostics}) {
        BeamBar::Button b; b.action = action; b.icon = BeamBar::IconStats; b.panel = 1;
        b.label = action == BeamBar::ActionStats ? "Статистика на экране" : "Сохранить отчёт";
        diagnosticButtons.append(b);
    }
    surface = bar.renderMenu(diagnosticButtons, 6, 1, 1280, 720, {12, 12}, 48,
                             "1920 × 1080 · 120 FPS", "Ctrl+Alt+Shift+B", row, origin, tile);
    require(surface, "diagnostics submenu renders");
    for (int i = 8; i < diagnosticButtons.size(); ++i) {
        const auto r = diagnosticButtons[i].rect;
        require(r.w > 0 && r.h > 0 && BeamBar::hitTest(diagnosticButtons, r.x + r.w / 2, r.y + r.h / 2) == i,
                "both diagnostic actions have separate clickable rows");
    }
    SDL_FreeSurface(surface);
    QVector<BeamBar::Button> compact;
    BeamBar::Button back; back.action = BeamBar::ActionMenuBack; back.label = "Назад"; back.icon = BeamBar::IconBack;
    compact.append(back);
    for (int i = 8; i < diagnosticButtons.size(); ++i) { auto b = diagnosticButtons[i]; b.panel = 0; compact.append(b); }
    row = 0;
    surface = bar.renderMenu(compact, 1, 1, 480, 360, {12, 12}, 48,
                             "1920 × 1080 · 120 FPS", "Ctrl+Alt+Shift+B", row, origin, tile);
    require(surface, "compact diagnostics fallback renders");
    for (int i = 0; i < compact.size(); ++i) {
        const auto r = compact[i].rect;
        require(r.w > 0 && r.h > 0 && origin.x + r.x >= 0 && origin.y + r.y >= 0 &&
                origin.x + r.x + r.w <= 480 && origin.y + r.y + r.h <= 360,
                "compact diagnostic rows stay within the window");
    }
    SDL_FreeSurface(surface);
    // Reused text elision must match a fresh menu after text, font/DPI or width
    // changes, including eviction and long untrusted labels that bypass caching.
    if (app.arguments().contains("--layout-only")) {
        for (int i = 0; i < 100; ++i) {
            auto warmButtons = menu();
            warmButtons[0].label = i % 9 ? QString("Компьютер %1: длинное название экрана").arg(i)
                                       : QString(300, QChar(0x0416));
            auto freshButtons = warmButtons;
            const float scale = i % 2 ? 1.0f : 2.0f;
            const int width = i % 3 ? 1280 : 640;
            int warmRow = 0, freshRow = 0; SDL_Point warmOrigin{}, freshOrigin{}; SDL_Rect warmTile{}, freshTile{};
            const QString caption = QString("Экран %1 · 120 FPS").arg(i);
            surface = bar.renderMenu(warmButtons, 3, scale, width, 720, {12, 12}, 48,
                                     caption, "Ctrl+Alt+Shift+B", warmRow, warmOrigin, warmTile);
            BeamBar fresh;
            SDL_Surface* expected = fresh.renderMenu(freshButtons, 3, scale, width, 720, {12, 12}, 48,
                                                     caption, "Ctrl+Alt+Shift+B", freshRow, freshOrigin, freshTile);
            require(surface && expected && surface->w == expected->w && surface->h == expected->h &&
                    surface->pitch == expected->pitch &&
                    std::memcmp(surface->pixels, expected->pixels, surface->h * surface->pitch) == 0,
                    "cached text matches fresh rendering after width, font and label changes");
            SDL_FreeSurface(surface); SDL_FreeSurface(expected);
        }
        std::puts("PASS: text cache matches fresh rendering across width, DPI, labels and eviction");
        std::puts("PASS: diagnostics actions are separately clickable; compact layout fits 480x360");
        return 0;
    }
    std::puts("PASS: diagnostics actions are separately clickable; compact layout fits 480x360");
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
