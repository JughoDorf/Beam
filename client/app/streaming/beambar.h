#pragma once

#include <QByteArray>
#include <QString>
#include <QImage>
#include <QVector>

#include "SDL_compat.h"
class QFontMetrics;
class QColor;

// Beam: session controls composited over the video, without another window.
// It only draws into SDL surfaces and hit-tests them; Session decides when they
// are shown and what the buttons do.
//
// Closed, it is a small white launcher tile. Open, the tile stays where it is and
// a dark menu opens beside it (icons, labels, shortcut hints, check marks); a row
// with a submenu shows it as a second panel next to that row. Windows too small
// for that fall back to one panel with a "back" row, which Session builds.
class BeamBar
{
public:
    enum Icon
    {
        IconNone, IconHide, IconShow, IconFullscreen, IconWindowed, IconSound, IconSoundOff,
        IconScreens, IconScreen, IconVirtualScreen, IconPip, IconSwap, IconDetach, IconClose,
        IconWindow, IconControl, IconViewOnly, IconStats, IconDisconnect, IconBack, IconPen,
        IconSettings, IconPin, IconEraser,
    };

    struct Button
    {
        int targetAppId = 0;    // Optional monitor for a local window action.
        int action = 0;         // app ID of a display, or one of the Action* values
        QString label;
        QString shortcut;       // right-aligned hint, e.g. "Ctrl+Alt+Shift+X"
        int icon = IconNone;
        bool active = false;    // checked: current display / option on
        bool enabled = true;
        bool submenu = false;   // opens a side panel (chevron)
        bool open = false;      // its side panel is shown now
        bool danger = false;    // red, e.g. Disconnect
        bool separator = false; // thin line above this row
        int panel = 0;          // 0: menu, 1: side panel of the open row
        int sliderValue = -1;   // 0..100: a volume slider instead of a command row.
        SDL_Rect rect = {};     // filled by renderMenu(), relative to the surface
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
        ActionDiagnosticsMenu = -20,
        ActionSaveDiagnostics = -21,
        ActionDrawingMenu = -22,
        ActionDrawingToggle = -23,
        ActionDrawingClear = -24,
        ActionDrawingInfo = -25,
        ActionDrawingYellow = -26,
        ActionDrawingRed = -27,
        ActionDrawingBlue = -28,
        ActionDrawingGreen = -29,
        ActionDrawingWidth = -30,
        ActionDrawingTool = -31,
        ActionDrawingOpacity = -32,
        ActionDrawingLifetime = -33,
        ActionOverlayMode = -34,
        ActionOverlayMenu = -37,
        ActionVolume = -38,
    };

    BeamBar();
    ~BeamBar();

    /** The closed launcher: a white rounded tile with the Beam logo, translucent until hovered.
     * Needs no font. Returns an ARGB8888 surface the caller owns. */
    SDL_Surface* renderLauncher(int size, bool hovered);

    /** The open menu beside the launcher tile at @p button (window coordinates, @p buttonSize
     * square). Fills each visible button's rect (relative to the returned surface; hidden or
     * scrolled-out rows get an empty rect), @p origin (the surface position in the window) and
     * @p tile (the launcher inside it, which closes the menu). @p scrollRow scrolls the menu
     * panel when it is taller than the window. Returns an ARGB8888 surface the caller owns. */
    SDL_Surface* renderMenu(QVector<Button>& buttons, int hoverIndex, float scale,
                            int windowWidth, int windowHeight, SDL_Point button, int buttonSize,
                            const QString& caption, const QString& hint, int& scrollRow,
                            SDL_Point& origin, SDL_Rect& tile);

    /** Optional horizontal panel. First primaryCount entries are icon buttons;
     * following entries are the popup rows for popupOwner (a primary index or -1).
     * Legacy callers use top/bottom centre. A nonnegative position selects the
     * configured anchor with independent automatic/manual sizing and margin.
     * Rectangles returned in buttons/body/popupBody are surface-relative; origin
     * is window-relative. Hidden popup rows have an empty rectangle. No native
     * window is created and the caller alone decides commands and interaction. */
    SDL_Surface* renderCompact(QVector<Button>& buttons, int primaryCount, int hoverIndex, int popupOwner,
                              float scale, int windowWidth, int windowHeight, bool bottom,
                              int& scrollRow, SDL_Point& origin, SDL_Rect& body, SDL_Rect& popupBody, float opacity = 1.0f,
                              int position = -1, bool automatic = false, int sizePercent = 100, int marginPercent = 30);

    /** Whether a side panel with @p rows rows fits beside the menu in this window. */
    static bool sidePanelFits(float scale, int windowWidth, int windowHeight, SDL_Point button,
                              int buttonSize, int rows);
    static int launcherSize(float scale, int maxWidth, int maxHeight, int sizePercent = 100);

    /** A closed launcher depends only on its pixel size and hover opacity.
     * Its existing renderer texture can be kept when both are unchanged. */
    bool launcherUnchanged(int size, int hoverIndex) const;

    // Index of the button at a point relative to the surface, or -1
    static int hitTest(const QVector<Button>& buttons, int x, int y);

private:
    QString fontFamily();
    void paintTile(QImage& image, const QRect& rect, int opacityPercent, bool shadow);
    // Hover redraws reuse what does not change: the logo tile and the panels with their shadows.
    const QImage& tileImage(int size);
    const QImage& panelImage(int width, int height, int radius, int shadow, float scale);
    const QImage& compactPanelImage(int width, int height, int radius, int shadow, float scale);
    const QImage& compactIconImage(int icon, int size, const QColor& color, float scale);
    QString elidedLabel(const QFontMetrics& metrics, const QString& fontKey, const QString& text, int width);

    QString m_FontFamily;
    bool m_FontLoaded = false;
    QImage m_Icon;
    QImage m_Tile;
    struct Panel { int width, height, radius, shadow; float scale; QImage image; };
    QVector<Panel> m_Panels;
    QVector<Panel> m_CompactPanels;
    struct CompactIcon { int icon, size; unsigned color; float scale; QImage image; };
    QVector<CompactIcon> m_CompactIcons;
    struct Label { QString fontKey, text, value; int width; };
    QVector<Label> m_Labels;
    int m_LastLauncherSize = 0;
    bool m_LastLauncherHovered = false;
};
