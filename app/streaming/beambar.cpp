#include "beambar.h"

#include "streaming/video/overlaymanager.h"

#include <cmath>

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
    : m_FontData(Overlay::OverlayManager::readUiFontData()),
      m_Font(nullptr),
      m_FontSize(0)
{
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

SDL_Surface* BeamBar::render(QVector<Button>& buttons, int hoverIndex, float scale)
{
    TTF_Font* font = fontFor(scale);
    if (font == nullptr || buttons.isEmpty()) {
        return nullptr;
    }

    const int outer = (int)std::lround(6 * scale);
    const int padX = (int)std::lround(14 * scale);
    const int padY = (int)std::lround(6 * scale);
    const int gap = (int)std::lround(4 * scale);
    const int separatorGap = (int)std::lround(10 * scale);
    const int radius = (int)std::lround(8 * scale);
    const int buttonRadius = (int)std::lround(5 * scale);
    const int textHeight = TTF_FontHeight(font);
    const int buttonHeight = textHeight + 2 * padY;

    // Lay out the buttons: displays first, then a separator and the mode button
    int x = outer;
    for (int i = 0; i < buttons.size(); i++) {
        if (i > 0) {
            x += buttons[i].action == ActionToggleMode ? separatorGap * 2 + 1 : gap;
        }
        int textWidth = 0, unused = 0;
        TTF_SizeUTF8(font, buttons[i].label.toUtf8().constData(), &textWidth, &unused);
        buttons[i].rect = {x, outer, textWidth + 2 * padX, buttonHeight};
        x += buttons[i].rect.w;
    }

    const int width = x + outer;
    const int height = buttonHeight + 2 * outer;
    SDL_Surface* surface = SDL_CreateRGBSurfaceWithFormat(0, width, height, 32, SDL_PIXELFORMAT_ARGB8888);
    if (surface == nullptr) {
        return nullptr;
    }
    SDL_FillRect(surface, nullptr, 0);

    // The bar hangs from the top edge of the window: only its bottom corners are round
    fillRoundedRect(surface, {0, 0, width, height}, radius, kBarColor, false, true);

    for (int i = 0; i < buttons.size(); i++) {
        const Button& button = buttons[i];
        const bool hover = i == hoverIndex && button.enabled;

        if (button.action == ActionToggleMode) {
            SDL_Rect separator = {button.rect.x - separatorGap - 1, outer + padY, 1, buttonHeight - 2 * padY};
            fillRoundedRect(surface, separator, 0, kSeparatorColor);
        }

        Rgba color = button.active ? (hover ? kButtonActiveHoverColor : kButtonActiveColor)
                                   : (hover ? kButtonHoverColor : kButtonColor);
        fillRoundedRect(surface, button.rect, buttonRadius, color);

        SDL_Surface* text = TTF_RenderUTF8_Blended(font, button.label.toUtf8().constData(),
                                                   button.enabled ? kTextColor : kDisabledTextColor);
        if (text != nullptr) {
            SDL_Rect dst = {button.rect.x + padX, button.rect.y + padY, text->w, text->h};
            SDL_SetSurfaceBlendMode(text, SDL_BLENDMODE_BLEND);
            SDL_BlitSurface(text, nullptr, surface, &dst);
            SDL_FreeSurface(text);
        }
    }

    return surface;
}

SDL_Surface* BeamBar::renderScrollbar(int width, int height, int thumbX, int thumbWidth, bool active)
{
    if (width <= 0 || height <= 0) {
        return nullptr;
    }

    SDL_Surface* surface = SDL_CreateRGBSurfaceWithFormat(0, width, height, 32, SDL_PIXELFORMAT_ARGB8888);
    if (surface == nullptr) {
        return nullptr;
    }
    SDL_FillRect(surface, nullptr, 0);

    // Thin until the pointer comes near, like the scroll bars of a remote desktop viewer
    const int barHeight = active ? height : qMax(4, height / 2);
    const int y = height - barHeight;
    fillRoundedRect(surface, {0, y, width, barHeight}, 0, {0x00, 0x00, 0x00, (Uint8)(active ? 0xA0 : 0x70)});

    const int margin = qMax(1, barHeight / 5);
    const Rgba thumbColor = active ? Rgba{0xE8, 0xEA, 0xEE, 0xE0} : Rgba{0xE8, 0xEA, 0xEE, 0x90};
    fillRoundedRect(surface, {thumbX + margin, y + margin, qMax(4, thumbWidth - 2 * margin), barHeight - 2 * margin},
                    (barHeight - 2 * margin) / 2, thumbColor);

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
