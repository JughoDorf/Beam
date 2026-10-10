#include "beambar.h"

#include "streaming/video/overlaymanager.h"

#include <cmath>
#include <QImage>
#include <QPainter>
#include <QSvgRenderer>

namespace {

struct Rgba
{
    Uint8 r, g, b, a;
};

const Rgba kBarColor = {0x1E, 0x22, 0x2A, 0xEB};
const Rgba kButtonColor = {0x2D, 0x33, 0x3D, 0xFF};
const Rgba kButtonHoverColor = {0x3D, 0x45, 0x53, 0xFF};
const Rgba kButtonActiveColor = {0x2F, 0x6F, 0xEB, 0xFF};
const Rgba kButtonActiveHoverColor = {0x45, 0x80, 0xF5, 0xFF};
const SDL_Color kTextColor = {0xF2, 0xF4, 0xF7, 0xFF};
const SDL_Color kDisabledTextColor = {0x8A, 0x90, 0x9A, 0xFF};
const Rgba kSeparatorColor = {0xFF, 0xFF, 0xFF, 0x30};

// Straight-alpha "over" blend of one color into an ARGB8888 pixel
void blendPixel(Uint32* pixel, Rgba color, float coverage)
{
    // Solid button interiors replace the destination; the bar interior starts
    // on transparent pixels. Both cases have an exact straight-alpha result.
    if (coverage == 1.0f && color.a != 0 && (color.a == 255 || (*pixel >> 24) == 0)) {
        *pixel = (Uint32(color.a) << 24) | (Uint32(color.r) << 16) |
                 (Uint32(color.g) << 8) | color.b;
        return;
    }
    const float srcA = (color.a / 255.0f) * coverage;
    if (srcA <= 0.0f) {
        return;
    }

    const Uint32 dst = *pixel;
    const float dstA = ((dst >> 24) & 0xFF) / 255.0f;
    const float outA = srcA + dstA * (1.0f - srcA);
    auto channel = [&](Uint8 src, int shift) {
        const float d = ((dst >> shift) & 0xFF) / 255.0f;
        const float out = (src / 255.0f * srcA + d * dstA * (1.0f - srcA)) / outA;
        return (Uint32)std::lround(out * 255.0f);
    };

    *pixel = ((Uint32)std::lround(outA * 255.0f) << 24) |
             (channel(color.r, 16) << 16) |
             (channel(color.g, 8) << 8) |
             channel(color.b, 0);
}

// Fills a rectangle with rounded corners, anti-aliased along the curve.
// Corners listed in roundTop/roundBottom are rounded, the others square.
void fillRoundedRect(SDL_Surface* surface, const SDL_Rect& rect, int radius, Rgba color,
                     bool roundTop = true, bool roundBottom = true)
{
    for (int y = SDL_max(rect.y, 0); y < SDL_min(rect.y + rect.h, surface->h); y++) {
        auto row = (Uint32*)((Uint8*)surface->pixels + y * surface->pitch);
        for (int x = SDL_max(rect.x, 0); x < SDL_min(rect.x + rect.w, surface->w); x++) {
            float coverage = 1.0f;

            // Distance from the nearest corner's circle center, if in a corner square
            const float px = x + 0.5f, py = y + 0.5f;
            float cx = -1, cy = -1;
            if (px < rect.x + radius) {
                cx = rect.x + radius;
            }
            else if (px > rect.x + rect.w - radius) {
                cx = rect.x + rect.w - radius;
            }
            if (py < rect.y + radius && roundTop) {
                cy = rect.y + radius;
            }
            else if (py > rect.y + rect.h - radius && roundBottom) {
                cy = rect.y + rect.h - radius;
            }
            if (cx >= 0 && cy >= 0) {
                const float distance = std::sqrt((px - cx) * (px - cx) + (py - cy) * (py - cy));
                coverage = SDL_clamp(radius - distance + 0.5f, 0.0f, 1.0f);
            }

            blendPixel(&row[x], color, coverage);
        }
    }
}

}

BeamBar::BeamBar()
    : m_Font(nullptr),
      m_FontSize(0),
      m_Icon(256, 256, QImage::Format_ARGB32_Premultiplied)
{
    m_Icon.fill(Qt::transparent);
    {
        QPainter painter(&m_Icon);
        QSvgRenderer icon(QStringLiteral(":/res/moonlight.svg"));
        icon.render(&painter);
    }
    if (TTF_Init() != 0) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "TTF_Init() failed: %s",
                    TTF_GetError());
    }
}

BeamBar::~BeamBar()
{
    if (m_Font != nullptr) {
        TTF_CloseFont(m_Font);
    }
    TTF_Quit();
}

TTF_Font* BeamBar::fontFor(float scale)
{
    const int size = (int)std::lround(15 * scale);
    if (m_Font != nullptr && m_FontSize == size) {
        return m_Font;
    }

    if (m_Font != nullptr) {
        TTF_CloseFont(m_Font);
        m_Font = nullptr;
    }
    if (m_FontData.isEmpty()) {
        // The launcher has no text. Load the menu font only on first expansion.
        m_FontData = Overlay::OverlayManager::readUiFontData();
    }
    if (m_FontData.isEmpty()) {
        return nullptr;
    }

    // m_FontData must stay around until the font is closed
    m_Font = TTF_OpenFontRW(SDL_RWFromConstMem(m_FontData.constData(), m_FontData.size()), 1, size);
    if (m_Font == nullptr) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "TTF_OpenFont() failed: %s",
                    TTF_GetError());
        return nullptr;
    }
    m_FontSize = size;
    return m_Font;
}

int BeamBar::visibleRows(float scale, int maxHeight)
{
    const int header = (int)std::lround(84 * scale);
    const int row = (int)std::lround(38 * scale);
    return SDL_max(1, (maxHeight - header) / SDL_max(1, row));
}

int BeamBar::launcherSize(float scale, int maxWidth, int maxHeight)
{
    const float fitted = SDL_max(0.5f, SDL_min(scale,
        SDL_min(maxWidth / 300.0f, maxHeight / 220.0f)));
    return SDL_min(SDL_min(maxWidth, maxHeight), (int)std::lround(48 * fitted));
}

bool BeamBar::launcherUnchanged(int size, int hoverIndex) const
{
    return size > 0 && m_LastLauncherSize == size && m_LastLauncherHovered == (hoverIndex == 0);
}

SDL_Surface* BeamBar::render(QVector<Button>& buttons, int hoverIndex, float scale,
                             int maxWidth, int maxHeight, const QString& subtitle,
                             bool expanded, int& scrollRow)
{
    // Small windows and high DPI must still keep the entire panel reachable.
    scale = SDL_min(scale, SDL_min(maxWidth / 300.0f, maxHeight / 220.0f));
    scale = SDL_max(0.5f, scale);
    if (buttons.isEmpty() || maxWidth <= 0 || maxHeight <= 0) {
        return nullptr;
    }
    const int outer = (int)std::lround(8 * scale);
    const int row = (int)std::lround(38 * scale);
    const int header = expanded ? (int)std::lround(84 * scale) : outer;
    const int count = expanded ? SDL_min(buttons.size(), visibleRows(scale, maxHeight)) : 1;
    scrollRow = expanded ? SDL_clamp(scrollRow, 0, SDL_max(0, (int)buttons.size() - count)) : 0;
    const int width = expanded ? SDL_min(maxWidth, (int)std::lround(340 * scale))
                               : launcherSize(scale, maxWidth, maxHeight);
    const int height = expanded ? SDL_min(maxHeight, header + count * row + outer) : width;
    SDL_Surface* surface = SDL_CreateRGBSurfaceWithFormat(0, width, height, 32, SDL_PIXELFORMAT_ARGB8888);
    if (surface == nullptr) {
        return nullptr;
    }
    SDL_FillRect(surface, nullptr, 0);
    if (!expanded) {
        buttons[0].rect = {0, 0, width, height};
        QImage image((uchar*)surface->pixels, width, height, surface->pitch, QImage::Format_ARGB32);
        QPainter painter(&image);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(24, 32, 48));
        const qreal radius = width / 6.0;
        painter.drawRoundedRect(QRectF(0, 0, width, height), radius, radius);
        const qreal padding = width * 7.0 / 48.0;
        // The same padded square as Android. Parse the embedded logo once per
        // session into a bounded image; hover reuses it and drag only moves it.
        painter.drawImage(QRectF(padding, padding, width - 2 * padding, height - 2 * padding), m_Icon);
        painter.end();
        // Apply opacity once to the completed icon, not separately to overlapping
        // SVG shapes (which would make the arrow more opaque than its background).
        const int opacity = hoverIndex == 0 ? 85 : 55;
        for (int y = 0; y < height; y++) {
            auto pixels = (Uint32*)((Uint8*)surface->pixels + y * surface->pitch);
            for (int x = 0; x < width; x++) {
                const Uint32 alpha = ((pixels[x] >> 24) * opacity) / 100;
                pixels[x] = (pixels[x] & 0xFFFFFF) | (alpha << 24);
            }
        }
        m_LastLauncherSize = width;
        m_LastLauncherHovered = hoverIndex == 0;
        return surface;
    }
    m_LastLauncherSize = 0;
    TTF_Font* font = fontFor(scale);
    if (font == nullptr) {
        SDL_FreeSurface(surface);
        return nullptr;
    }
    fillRoundedRect(surface, {0, 0, width, height}, (int)std::lround(12 * scale), kBarColor, false, true);

    auto drawText = [&](const QString& label, SDL_Rect area, SDL_Color color) {
        QString fitted = label;
        int tw = 0, th = 0;
        while (!fitted.isEmpty()) {
            TTF_SizeUTF8(font, fitted.toUtf8().constData(), &tw, &th);
            if (tw <= area.w) break;
            fitted.chop(1);
        }
        SDL_Surface* text = TTF_RenderUTF8_Blended(font, fitted.toUtf8().constData(), color);
        if (text != nullptr) {
            SDL_Rect dst = {area.x, area.y + (area.h - text->h) / 2, text->w, text->h};
            SDL_SetSurfaceBlendMode(text, SDL_BLENDMODE_BLEND);
            SDL_BlitSurface(text, nullptr, surface, &dst);
            SDL_FreeSurface(text);
        }
    };
    if (expanded) {
        drawText("Beam · меню сеанса", {outer * 2, outer, width - outer * 4, row}, kTextColor);
        drawText(subtitle, {outer * 2, outer + row, width - outer * 4, row - outer}, kDisabledTextColor);
    }
    for (int i = 0; i < buttons.size(); i++) {
        Button& button = buttons[i];
        button.rect = {};
        if (i < scrollRow || i >= scrollRow + count) continue;
        button.rect = {outer, header + (i - scrollRow) * row, width - outer * 2, row - outer / 2};
        const bool hover = i == hoverIndex && button.enabled;
        const Rgba color = button.active ? (hover ? kButtonActiveHoverColor : kButtonActiveColor)
                                        : (hover ? kButtonHoverColor : kButtonColor);
        fillRoundedRect(surface, button.rect, (int)std::lround(6 * scale), color);
        drawText(button.label, {button.rect.x + outer, button.rect.y,
                               button.rect.w - outer * 2, button.rect.h},
                 button.enabled ? kTextColor : kDisabledTextColor);
    }
    if (expanded && buttons.size() > count) {
        // Scroll position is visible; wheel and keyboard reach every entry.
        const int track = height - header - outer;
        const int thumb = SDL_max(4, track * count / buttons.size());
        const int y = header + (track - thumb) * scrollRow / SDL_max(1, (int)buttons.size() - count);
        fillRoundedRect(surface, {width - outer / 2, y, SDL_max(2, outer / 3), thumb}, 1, kSeparatorColor);
    }
    return surface;
}

int BeamBar::hitTest(const QVector<Button>& buttons, int x, int y)
{
    for (int i = 0; i < buttons.size(); i++) {
        const SDL_Rect& r = buttons[i].rect;
        if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) {
            return i;
        }
    }
    return -1;
}
