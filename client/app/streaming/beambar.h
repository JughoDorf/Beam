#pragma once

#include <QByteArray>
#include <QString>
#include <QImage>
#include <QVector>

#include "SDL_compat.h"
#include <SDL_ttf.h>

// Beam: session controls composited over the video, without another window.
// It only draws the bar into an SDL surface and hit-tests it; Session decides
// when it is shown and what the buttons do.
class BeamBar
{
public:
    struct Button
    {
        int targetAppId = 0;    // Optional monitor for a local window action.
        int action = 0;         // app ID of a display, or one of the Action* values
        QString label;
        bool active = false;    // current display / current mode
        bool enabled = true;
        SDL_Rect rect = {};     // filled by render(), relative to the bar
    };

    enum
    {
        ActionToggleMode = -1,
        ActionOpen = -2,
        ActionClose = -3,
        ActionFullscreen = -4,
        ActionStats = -5,
        ActionAudio = -6,
        ActionHide = -7,
        ActionDisconnect = -8,
        ActionWindowMenu = -9,
        ActionOpenWindow = -10,
        ActionPipMenu = -11,
        ActionOpenPip = -12,
        ActionClosePip = -13,
        ActionDetachPip = -14,
        ActionMenuBack = -15,
        ActionDisplaysMenu = -16,
        ActionControlMenu = -17,
        ActionMediaMenu = -18,
        ActionSwapPip = -19,
    };

    BeamBar();
    ~BeamBar();

    // Draws the bar at the given UI scale (1.0 = 96 DPI). Fills each button's rect.
    // Returns an ARGB8888 surface the caller owns, or nullptr on failure.
    /** Render a bounded menu or its compact launcher. Button rects are clipped to
     * visible rows, so invisible/partially clipped entries cannot be activated. */
    SDL_Surface* render(QVector<Button>& buttons, int hoverIndex, float scale,
                        int maxWidth, int maxHeight, const QString& subtitle,
                        bool expanded, int& scrollRow);
    static int visibleRows(float scale, int maxHeight);
    static int launcherSize(float scale, int maxWidth, int maxHeight);

    /** A closed launcher depends only on its pixel size and hover opacity.
     * Its existing renderer texture can be kept when both are unchanged. */
    bool launcherUnchanged(int size, int hoverIndex) const;

    // Index of the button at a point relative to the bar, or -1
    static int hitTest(const QVector<Button>& buttons, int x, int y);

private:
    TTF_Font* fontFor(float scale);

    QByteArray m_FontData;
    TTF_Font* m_Font;
    int m_FontSize;
    QImage m_Icon;
    int m_LastLauncherSize = 0;
    bool m_LastLauncherHovered = false;
};
