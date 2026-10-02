#pragma once

#include <QString>
#include <atomic>

#include "SDL_compat.h"
#include <SDL_ttf.h>

namespace Overlay {

enum OverlayType {
    OverlayDebug,
    OverlayStatusUpdate,
    OverlayBeamBar, // Beam: screen switcher, top center, drawn by BeamBar
    OverlayMax
};

class IOverlayRenderer
{
public:
    virtual ~IOverlayRenderer() = default;

    virtual void notifyOverlayUpdated(OverlayType type) = 0;
};

class OverlayManager
{
public:
    OverlayManager();
    ~OverlayManager();

    bool isOverlayEnabled(OverlayType type);
    char* getOverlayText(OverlayType type);
    void updateOverlayText(OverlayType type, const char* text);
    int getOverlayMaxTextLength();
    void setOverlayTextUpdated(OverlayType type);
    void setOverlayState(OverlayType type, bool enabled);
    SDL_Color getOverlayColor(OverlayType type);
    int getOverlayFontSize(OverlayType type);
    SDL_Surface* getUpdatedOverlaySurface(OverlayType type);

    // Beam: show a ready-made surface (takes ownership), or hide the overlay with nullptr
    void setOverlaySurface(OverlayType type, SDL_Surface* surface);
    void setOverlayColor(OverlayType type, SDL_Color color);
    // Publish both coordinates together to the main/decoder rendering threads.
    void setBeamPosition(SDL_Point point)
    {
        m_BeamPosition.store((Uint64(Uint32(point.x)) << 32) | Uint32(point.y), std::memory_order_relaxed);
    }
    SDL_Point beamPosition() const
    {
        const Uint64 position = m_BeamPosition.load(std::memory_order_relaxed);
        return {int(position >> 32), int(Uint32(position))};
    }

    // Beam: a font with Cyrillic for messages and the screen switcher
    // (Segoe UI on Windows; the built-in ModeSeven font has Latin only)
    static QByteArray readUiFontData();

    void setOverlayRenderer(IOverlayRenderer* renderer);

private:
    void notifyOverlayUpdated(OverlayType type);
    SDL_Surface* RenderTextOutlinedWrapped(TTF_Font* font, const char* text, SDL_Color textColor, SDL_Color outlineColor, int outlineWidth, int wrapWidth);

    struct {
        bool enabled;
        int fontSize;
        SDL_Color color;
        char text[1024];

        TTF_Font* font;
        SDL_Surface* surface;
    } m_Overlays[OverlayMax];
    std::atomic<Uint64> m_BeamPosition {0};
    IOverlayRenderer* m_Renderer;
    QByteArray m_FontData;
    QByteArray m_UiFontData;
};

}
