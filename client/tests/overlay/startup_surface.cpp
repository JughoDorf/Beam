#define SDL_MAIN_HANDLED
#include "streaming/video/overlaymanager.h"
#include "streaming/beambar.h"
#include <QGuiApplication>
#include <QImage>
#include <cstdio>
#include <cstdlib>

static void require(bool ok, const char* label)
{
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", label); std::exit(1); }
}
class Renderer : public Overlay::IOverlayRenderer {
public:
    Overlay::OverlayManager& manager;
    int launchers = 0;
    int stats = 0;
    QString capture;
    explicit Renderer(Overlay::OverlayManager& overlay) : manager(overlay) {}
    void notifyOverlayUpdated(Overlay::OverlayType type) override {
        auto* surface = manager.getUpdatedOverlaySurface(type);
        if (type == Overlay::OverlayBeamBar && manager.isOverlayEnabled(type)) {
            require(surface && surface->w == 48 && surface->h == 48, "renderer receives queued launcher pixels at attachment");
            ++launchers;
        }
        if (type == Overlay::OverlayDebug && surface) {
            const QImage card(static_cast<const uchar*>(surface->pixels), surface->w, surface->h,
                              surface->pitch, QImage::Format_ARGB32);
            require(card.width() > 100 && card.width() < 580 && card.height() < 230, "stats card is compact");
            require(card.pixelColor(0, 0).alpha() == 0 && card.pixelColor(30, 21).alpha() > 100,
                    "rounded card has a translucent backdrop");
            if (!capture.isEmpty()) require(card.save(capture), "saved stats card");
            ++stats;
        }
        SDL_FreeSurface(surface);
    }
};
int main(int argc, char** argv)
{
    QGuiApplication app(argc, argv);
    BeamBar bar;
    Overlay::OverlayManager manager;
    Renderer first(manager), replacement(manager);
    manager.setOverlaySurface(Overlay::OverlayBeamBar, bar.renderLauncher(48, false));
    require(manager.isOverlayEnabled(Overlay::OverlayBeamBar), "classic launcher is queued before a decoder exists");
    manager.setOverlayRenderer(&first);
    require(first.launchers == 1, "launcher is uploaded without a hotkey, hover or second render");
    manager.setOverlayRenderer(nullptr);
    manager.setOverlaySurface(Overlay::OverlayBeamBar, bar.renderLauncher(48, false));
    manager.setOverlayRenderer(&replacement);
    require(replacement.launchers == 1, "queued launcher also survives renderer replacement");
    manager.setOverlayRenderer(nullptr);
    manager.setOverlaySurface(Overlay::OverlayBeamBar, nullptr);
    manager.setOverlayRenderer(&first);
    require(first.launchers == 1 && !manager.isOverlayEnabled(Overlay::OverlayBeamBar), "explicitly hidden/compact overlay stays hidden at attachment");
    if (app.arguments().size() > 1) first.capture = app.arguments().at(1);
    manager.setOverlayState(Overlay::OverlayDebug, true);
    manager.updateOverlayText(Overlay::OverlayDebug, "1920×1080 · 120 FPS · H.264\nСеть   RTT 4 мс · разброс 1 мс\nВидео  15.2 Мбит/с · пропуски кадров 0.00%\nКадры  119.9 получено · 119.8 показано\nХост   3.1 мс · декодирование 1.4 мс · очередь 0.5 мс");
    require(first.stats == 1, "renderer receives the performance card");
    manager.setOverlayState(Overlay::OverlayDebug, false);
    require(!manager.isOverlayEnabled(Overlay::OverlayDebug), "statistics stay hidden after closing");
    manager.setOverlayRenderer(nullptr);
    std::puts("PASS: real OverlayManager/BeamBar startup, queued surface upload and explicit hidden state");
}
