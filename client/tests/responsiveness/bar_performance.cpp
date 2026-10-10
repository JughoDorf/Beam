#define SDL_MAIN_HANDLED
#include "streaming/beambar.h"
#include "baseline_beambar.h"
#include "streaming/video/overlaymanager.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QStandardPaths>
#include <cstdio>
#include <cstdlib>
#include <cstring>

static int fontReads = 0;
QByteArray Overlay::OverlayManager::readUiFontData() {
    ++fontReads;
    QFile file("C:/Windows/Fonts/seguisb.ttf");
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}
static void require(bool ok, const char* reason) { if (!ok) { std::fprintf(stderr, "FAIL: %s\n", reason); std::exit(1); } }
template<class Bar> static QVector<typename Bar::Button> buttons() {
    QVector<typename Bar::Button> result;
    for (const auto& label : QStringList{"Вернуться к экрану · Esc", "Экран 1", "Экран 2", "Экран 3", "Только просмотр",
                                        "На весь экран", "Статистика · FPS и задержка", "Выключить звук", "Скрыть кнопку Beam", "Отключиться"}) {
        typename Bar::Button button; button.label = label; button.active = result.size() == 2; button.enabled = result.size() != 4;
        result.append(button);
    }
    return result;
}
int main(int argc, char** argv) {
    QCoreApplication app(argc, argv); BeamBar current;
    require(fontReads == 0, "launcher construction does not load menu font");
    auto launcher = buttons<BeamBar>();
    int launcherRow = 0;
    auto surface = current.render(launcher, -1, 1, 900, 600, "ignored", false, launcherRow);
    require(surface && fontReads == 0 && current.launcherUnchanged(48, -1), "launcher is font-free and reusable");
    require(current.launcherUnchanged(48, 9), "non-hover states share the same opacity");
    require(!current.launcherUnchanged(48, 0) && !current.launcherUnchanged(72, -1), "hover and DPI change require update");
    SDL_FreeSurface(surface);
    surface = current.render(launcher, 0, 1, 900, 600, "ignored", false, launcherRow);
    require(surface && current.launcherUnchanged(48, 0), "hover updates cached opacity");
    SDL_FreeSurface(surface);
    surface = current.render(launcher, -1, 1, 900, 600, "menu", true, launcherRow);
    require(surface && fontReads == 1 && !current.launcherUnchanged(48, 0), "menu invalidates launcher and loads font once");
    SDL_FreeSurface(surface);
    BeamBarBaseline baseline;
    auto a = buttons<BeamBar>();
    auto b = buttons<BeamBarBaseline>();
    int cases = 0;
    for (auto size : {QSize(320,220), QSize(640,480), QSize(1280,960), QSize(1920,1440)})
        for (float scale : {0.5f,1.0f,1.5f,2.0f,3.0f})
            for (int hover : {-1,2,4,9})
                for (bool expanded : {false,true})
                    for (int offset : {0,7}) {
                        int rowA = offset, rowB = offset;
                        auto old = baseline.render(b, hover, scale, size.width(), size.height(), "1920 × 1080 · запрос 120 FPS", expanded, rowB);
                        auto now = current.render(a, hover, scale, size.width(), size.height(), "1920 × 1080 · запрос 120 FPS", expanded, rowA);
                        require(old && now && rowA == rowB && old->w == now->w && old->h == now->h && old->pitch == now->pitch, "geometry matches baseline");
                        require(std::memcmp(old->pixels, now->pixels, size_t(now->pitch) * now->h) == 0, "every rendered pixel matches baseline");
                        for (int i = 0; i < a.size(); ++i) require(std::memcmp(&a[i].rect, &b[i].rect, sizeof(SDL_Rect)) == 0, "hit regions match baseline");
                        SDL_FreeSurface(now); SDL_FreeSurface(old); ++cases;
                    }
    std::printf("PASS %d complete renders: pixels, alpha, corners, text, geometry and hit regions match baseline\n", cases);
    for (float scale : {1.0f,1.5f,2.0f,3.0f}) {
        qint64 oldNs = 0, newNs = 0;
        for (int iteration = 0; iteration < 80; ++iteration) {
            const auto drawOld = [&] {
                int row = 0; QElapsedTimer timer; timer.start();
                auto surface = baseline.render(b, iteration % a.size(), scale, 1920, 1440, "1920 × 1080 · запрос 120 FPS", true, row);
                auto elapsed = timer.nsecsElapsed(); require(surface, "baseline renders"); SDL_FreeSurface(surface); return elapsed;
            };
            const auto drawNew = [&] {
                int row = 0; QElapsedTimer timer; timer.start();
                auto surface = current.render(a, iteration % a.size(), scale, 1920, 1440, "1920 × 1080 · запрос 120 FPS", true, row);
                auto elapsed = timer.nsecsElapsed(); require(surface, "optimized renderer works"); SDL_FreeSurface(surface); return elapsed;
            };
            if (iteration % 2) { newNs += drawNew(); oldNs += drawOld(); }
            else { oldNs += drawOld(); newNs += drawNew(); }
        }
        std::printf("BENCH scale %.1f: baseline %.3f ms/render, optimized %.3f ms/render, ratio %.2fx\n",
                    scale, oldNs / 80e6, newNs / 80e6, double(oldNs) / newNs);
    }
}
