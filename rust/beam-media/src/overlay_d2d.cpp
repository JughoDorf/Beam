#define NOMINMAX
#include <d3d11.h>
#include <d2d1_1.h>
#include <dwrite.h>
#include <dxgi.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <new>
#include <string_view>

#include "overlay.h"

namespace {
    template<typename T>
    struct Com {
        T *value = nullptr;
        ~Com() { reset(); }
        Com() = default;
        Com(const Com &) = delete;
        Com &operator=(const Com &) = delete;
        T **put() { reset(); return &value; }
        void reset() { if (value) value->Release(); value = nullptr; }
        T *operator->() const { return value; }
        explicit operator bool() const { return value != nullptr; }
    };

    enum : uint32_t {
        Accent = 1u, Hover = 1u << 1, Logo = 1u << 2, Panel = 1u << 3,
        Row = 1u << 4, Title = 1u << 5, Danger = 1u << 6, Slider = 1u << 7,
        TextOnly = 1u << 24, ClassicLogo = 1u << 26, Trailing = 1u << 27,
        Toast = 1u << 28, Amber = 1u << 29, Green = 1u << 30,
    };

    struct Cell {
        SDL_FRect rect {};
        std::array<wchar_t, 128> text {};
        uint32_t style = 0;
        Com<IDWriteTextLayout> layout;
    };

    D2D1_COLOR_F color(uint32_t rgb, float alpha = 1.0f) {
        return D2D1::ColorF(rgb, alpha);
    }

    D2D1_RECT_F bounds(SDL_FRect r) {
        return D2D1::RectF(r.x, r.y, r.x + r.w, r.y + r.h);
    }
}

struct beam_overlay {
    std::array<Cell, BEAM_OVERLAY_MAX_ITEMS> cells;
    std::array<beam_overlay_ink, BEAM_OVERLAY_MAX_INK> ink {};
    size_t count = 0, ink_count = 0;
    SDL_Texture *texture = nullptr;
    Com<ID2D1Factory1> factory;
    Com<ID2D1Device> device;
    Com<ID2D1DeviceContext> target;
    Com<ID2D1Bitmap1> bitmap;
    Com<ID2D1Bitmap> brand;
    Com<ID2D1SolidColorBrush> brush;
    Com<IDWriteFactory> write;
    int width = 0, height = 0;
    float dpi = 0;
    bool dirty = true;
    uint32_t renders = 0;
    Uint64 retry_after = 0;

    ~beam_overlay() { clear_surface(); }

    void clear_surface() {
        if (target) target->SetTarget(nullptr);
        bitmap.reset();
        if (texture) SDL_DestroyTexture(texture);
        texture = nullptr;
    }

    bool init(SDL_Renderer *renderer, SDL_Surface *logo) {
        brand.reset();
        const auto properties = SDL_GetRendererProperties(renderer);
        auto d3d = static_cast<ID3D11Device *>(SDL_GetPointerProperty(
            properties, SDL_PROP_RENDERER_D3D11_DEVICE_POINTER, nullptr));
        if (!d3d) return false;
        Com<IDXGIDevice> dxgi;
        if (FAILED(d3d->QueryInterface(IID_PPV_ARGS(dxgi.put())))
            || FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,
                __uuidof(ID2D1Factory1), nullptr, reinterpret_cast<void **>(factory.put())))
            || FAILED(factory->CreateDevice(dxgi.value, device.put()))
            || FAILED(device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, target.put()))
            || FAILED(target->CreateSolidColorBrush(color(0xffffff), brush.put()))) {
            target.reset();
            return false;
        }
        if (!write && FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown **>(write.put())))) {
            target.reset();
            return false;
        }
        target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        if (logo) {
            target->CreateBitmap(D2D1::SizeU(logo->w, logo->h), logo->pixels, logo->pitch,
                D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)),
                brand.put());
        }
        return true;
    }

    bool allocate(SDL_Renderer *renderer, int w, int h, float scale_dpi) {
        if (texture && width == w && height == h && dpi == scale_dpi) return true;
        clear_surface();
        texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_BGRA32, SDL_TEXTUREACCESS_TARGET, w, h);
        if (!texture) return false;
        auto raw = static_cast<ID3D11Texture2D *>(SDL_GetPointerProperty(
            SDL_GetTextureProperties(texture), SDL_PROP_TEXTURE_D3D11_TEXTURE_POINTER, nullptr));
        Com<IDXGISurface> surface;
        if (!raw || FAILED(raw->QueryInterface(IID_PPV_ARGS(surface.put())))
            || FAILED(target->CreateBitmapFromDxgiSurface(surface.value,
                D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
                    scale_dpi, scale_dpi), bitmap.put()))
            || !SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND_PREMULTIPLIED)) {
            clear_surface();
            return false;
        }
        width = w;
        height = h;
        dpi = scale_dpi;
        target->SetDpi(dpi, dpi);
        target->SetTarget(bitmap.value);
        dirty = true;
        return true;
    }

    void fill(SDL_FRect rect, float radius, uint32_t rgb, float alpha) {
        brush->SetColor(color(rgb, alpha));
        target->FillRoundedRectangle(D2D1::RoundedRect(bounds(rect), radius, radius), brush.value);
    }

    void outline(SDL_FRect rect, float radius, uint32_t rgb, float alpha) {
        brush->SetColor(color(rgb, alpha));
        target->DrawRoundedRectangle(D2D1::RoundedRect(bounds(rect), radius, radius), brush.value);
    }

    void line(float x, float y, float to_x, float to_y, float width, uint32_t rgb, float alpha) {
        brush->SetColor(color(rgb, alpha));
        target->DrawLine(D2D1::Point2F(x, y), D2D1::Point2F(to_x, to_y), brush.value, width);
    }

    void label(Cell &cell, uint32_t rgb, float alpha) {
        auto [x,y,w,h] = cell.rect;
        if (!cell.text[0] || w <= 0 || h <= 0) return;
        const bool glyph = cell.text[0] >= 0xe700 && cell.text[0] <= 0xe9ff && !cell.text[1];
        const bool left = !glyph && (cell.style & (Row | Title));
        const float inset = left ? std::min(w / 8, 6.0f) : 0;
        const float text_height = cell.style & Slider ? h / 2 : h;
        if (!cell.layout) {
            Com<IDWriteTextFormat> format;
            const float size = glyph ? ((cell.style & Trailing) ? 0.32f : 0.46f) * h :
                ((cell.style & Slider) ? 0.24f : (cell.style & (Title | Toast)) ? 0.46f : 0.38f) * h;
            if (FAILED(write->CreateTextFormat(glyph ? L"Segoe MDL2 Assets" : L"Segoe UI",
                nullptr, cell.style & Title ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_MEDIUM,
                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, std::max(1.0f, size), L"ru-RU", format.put()))) return;
            format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            format->SetTextAlignment(left ? DWRITE_TEXT_ALIGNMENT_LEADING : DWRITE_TEXT_ALIGNMENT_CENTER);
            format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            Com<IDWriteInlineObject> ellipsis;
            if (!glyph && SUCCEEDED(write->CreateEllipsisTrimmingSign(format.value, ellipsis.put()))) {
                const DWRITE_TRIMMING trimming {DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
                format->SetTrimming(&trimming, ellipsis.value);
            }
            if (FAILED(write->CreateTextLayout(cell.text.data(), static_cast<UINT32>(std::wstring_view(cell.text.data()).size()),
                format.value, w - inset * 2, text_height, cell.layout.put()))) return;
        }
        brush->SetColor(color(rgb, alpha));
        target->DrawTextLayout(D2D1::Point2F(x + inset, y), cell.layout.value, brush.value, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }

    void draw_cell(Cell &cell) {
        const auto style = cell.style;
        const auto r = cell.rect;
        const bool hovered = style & Hover, active = style & Accent;
        const bool work = (style & (1u << 31)) != 0;
        const uint32_t accent = work ? 0x87b49a : 0x3b82f6;
        const uint32_t selected = work ? 0x344b3b : 0x1c345e;
        const uint32_t highlight = work ? 0xb4dac1 : 0xb8d5ff;
        const float alpha = ((style >> 8) & 255) / 100.0f;
        const uint32_t tint = style & Amber ? 0xf59e0b : style & Green ? 0x22c55e : accent;
        if (style & Toast) {
            fill(r, r.h / 2, 0x0f1729, 0.94f * alpha);
            outline(r, r.h / 2, tint, 0.64f * alpha);
            const float x = r.x + r.h * 0.52f, y = r.y + r.h / 2;
            if (style & Amber) {
                line(x, y - 5, x, y + 1, 1.8f, tint, alpha);
                brush->SetColor(color(tint, alpha));
                target->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x, y + 4), 1.1f, 1.1f), brush.value);
            } else {
                line(x - 4, y, x - 1, y + 3, 1.8f, tint, alpha);
                line(x - 1, y + 3, x + 5, y - 4, 1.8f, tint, alpha);
            }
            return;
        }
        if (style & Panel) {
            fill({r.x, r.y + 3, r.w, r.h}, 12, 0x000000, alpha * 0.26f);
            fill(r, 12, 0x131c2e, alpha * 0.97f);
            outline(r, 12, 0x263652, alpha);
            return;
        }
        if (style & ClassicLogo) {
            fill(r, r.w * 0.23f, active ? selected : hovered ? 0x1c2a42 : 0x151f32, alpha);
            outline(r, r.w * 0.23f, active || hovered ? accent : 0x3e5677, alpha);
            const float x = r.x + r.w * 0.50f, y = r.y + r.h * 0.50f;
            if (brand) {
                const float size = std::min(r.w, r.h) * 0.36f;
                target->DrawBitmap(brand.value, D2D1::RectF(x - size, y - size, x + size, y + size), alpha,
                    D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                return;
            }
            const float d = r.w * 0.15f;
            line(x - d * 1.3f, y, x + d * 0.85f, y, d * 0.34f, highlight, alpha);
            line(x + d * 0.15f, y - d, x + d * 1.15f, y, d * 0.35f, 0xf1f5f9, alpha);
            line(x + d * 1.15f, y, x + d * 0.15f, y + d, d * 0.35f, 0xf1f5f9, alpha);
            return;
        }
        if (!(style & TextOnly) && (hovered || active)) {
            fill(r, std::min(r.h, r.w) * 0.20f, style & Danger ? 0x54283a : active ? selected : 0x1c2a42, alpha);
        }
        label(cell, style & Danger ? 0xfca5a5 : style & (Accent | Title) ? highlight : 0xf1f5f9, alpha);
        if (style & Title) line(r.x, r.y + r.h, r.x + r.w, r.y + r.h, 1, 0x263652, alpha);
        if (style & Slider) {
            const float x = r.x + r.w / 14, y = r.y + r.h * 0.72f;
            const float length = r.w * 6 / 7;
            const float filled = length * ((style >> 16) & 255) / 100.0f;
            fill({x, y, length, 3}, 1.5f, 0x334155, alpha);
            if (filled > 0) fill({x, y, filled, 3}, 1.5f, accent, alpha);
            brush->SetColor(color(highlight, alpha));
            target->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x + filled, y + 1.5f), 5, 5), brush.value);
        }
    }

    bool redraw() {
        target->BeginDraw();
        target->Clear(D2D1::ColorF(0, 0.0f));
        for (size_t i = 0; i < ink_count; ++i) {
            auto mark = ink[i];
            line(mark.x0, mark.y0, mark.x1, mark.y1, mark.width, mark.color, mark.alpha);
            brush->SetColor(color(mark.color, mark.alpha));
            float radius = mark.width / 2;
            target->FillEllipse(D2D1::Ellipse(D2D1::Point2F(mark.x1, mark.y1), radius, radius), brush.value);
        }
        for (size_t i = 0; i < count; ++i) draw_cell(cells[i]);
        if (FAILED(target->EndDraw())) {
            clear_surface();
            target.reset();
            return false;
        }
        dirty = false;
        ++renders;
        return true;
    }
};

extern "C" void beam_overlay_clear(beam_overlay **overlay) {
    delete *overlay;
    *overlay = nullptr;
}

extern "C" void beam_overlay_update(beam_overlay **out, const beam_overlay_item *items, size_t count,
                                   const beam_overlay_ink *ink, size_t ink_count) {
    if (!*out && (count || ink_count)) *out = new (std::nothrow) beam_overlay;
    auto overlay = *out;
    if (!overlay) return;
    count = std::min(count, overlay->cells.size());
    ink_count = std::min(ink_count, overlay->ink.size());
    overlay->dirty |= overlay->count != count || overlay->ink_count != ink_count;
    overlay->count = count;
    overlay->ink_count = ink_count;
    if (ink_count && std::memcmp(ink, overlay->ink.data(), ink_count * sizeof(*ink)) != 0) {
        std::copy_n(ink, ink_count, overlay->ink.begin());
        overlay->dirty = true;
    }
    for (size_t i = 0; i < overlay->count; ++i) {
        auto &cell = overlay->cells[i];
        const auto &item = items[i];
        const auto text = reinterpret_cast<const wchar_t *>(item.text);
        constexpr auto fonts = Row | Title | Slider | Trailing | Toast;
        if (((item.style ^ cell.style) & fonts) || item.rect.w != cell.rect.w || item.rect.h != cell.rect.h
            || std::wstring_view(cell.text.data()) != text) {
            const auto view = std::wstring_view(text).substr(0, cell.text.size() - 1);
            std::copy(view.begin(), view.end(), cell.text.begin());
            cell.text[view.size()] = 0;
            cell.layout.reset();
            overlay->dirty = true;
        }
        overlay->dirty |= cell.rect.x != item.rect.x || cell.rect.y != item.rect.y || cell.style != item.style;
        cell.rect = item.rect;
        cell.style = item.style;
    }
}

extern "C" bool beam_overlay_draw(beam_overlay *overlay, SDL_Renderer *renderer, int width, int height, float dpi, SDL_Surface *logo) {
    if (!overlay || (!overlay->count && !overlay->ink_count)) return true;
    if (width <= 0 || height <= 0 || SDL_GetTicks() < overlay->retry_after) return true;
    if (overlay->dirty || !overlay->texture || overlay->width != width || overlay->height != height || overlay->dpi != dpi) {
        if (!SDL_FlushRenderer(renderer)) return false;
        if ((!overlay->target && !overlay->init(renderer, logo)) || !overlay->allocate(renderer, width, height, dpi) || !overlay->redraw()) {
            overlay->retry_after = SDL_GetTicks() + 1000;
            return true;
        }
    }
    return SDL_RenderTexture(renderer, overlay->texture, nullptr, nullptr);
}

extern "C" uint32_t beam_overlay_render_count(const beam_overlay *overlay) {
    return overlay ? overlay->renders : 0;
}
