#pragma once

#include <QByteArray>
#include <QString>
#include <QVector>

#include "SDL_compat.h"
#include <SDL_ttf.h>

// Beam: the screen switcher shown over the video at the top of the stream window.
// It only draws the bar into an SDL surface and hit-tests it; Session decides
// when it is shown and what the buttons do.
class BeamBar
{
public:
    struct Button
    {
        int action = 0;         // app ID of a display, or one of the Action* values
        QString label;
        bool active = false;    // current display / current mode
        bool enabled = true;
        SDL_Rect rect = {};     // filled by render(), relative to the bar
    };

    enum
    {
        ActionToggleMode = -1,
    };

    BeamBar();
    ~BeamBar();

    // Draws the bar at the given UI scale (1.0 = 96 DPI). Fills each button's rect.
    // Returns an ARGB8888 surface the caller owns, or nullptr on failure.
    SDL_Surface* render(QVector<Button>& buttons, int hoverIndex, float scale);

    // Index of the button at a point relative to the bar, or -1
    static int hitTest(const QVector<Button>& buttons, int x, int y);

    // Scroll bar of "all screens": a track with the visible part as the thumb.
    // Returns an ARGB8888 surface the caller owns, or nullptr on failure.
    SDL_Surface* renderScrollbar(int width, int height, int thumbX, int thumbWidth, bool active);

private:
    TTF_Font* fontFor(float scale);

    QByteArray m_FontData;
    TTF_Font* m_Font;
    int m_FontSize;
};
