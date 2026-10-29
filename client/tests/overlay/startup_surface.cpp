#define SDL_MAIN_HANDLED
#include "streaming/video/overlaymanager.h"
#include "streaming/beambar.h"
#include <QGuiApplication>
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
    explicit Renderer(Overlay::OverlayManager& overlay) : manager(overlay) {}
    void notifyOverlayUpdated(Overlay::OverlayType type) override {
        auto* surface = manager.getUpdatedOverlaySurface(type);
        if (type == Overlay::OverlayBeamBar && manager.isOverlayEnabled(type)) {
            require(surface && surface->w == 48 && surface->h == 48, "renderer receives queued launcher pixels at attachment");
            ++launchers;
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
    manager.setOverlayRenderer(nullptr);
    std::puts("PASS: real OverlayManager/BeamBar startup, queued surface upload and explicit hidden state");
}
