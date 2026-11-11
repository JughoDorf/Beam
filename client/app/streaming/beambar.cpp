#include "beambar.h"
#include "beamoverlaydrag.h"
#include "beamcompactlayout.h"

#include "streaming/video/overlaymanager.h"

#include <cmath>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QSvgRenderer>

namespace {

const QColor kPanel(22, 24, 30, 247);
const QColor kBorder(255, 255, 255, 22);
const QColor kHover(255, 255, 255, 22);
const QColor kOpen(255, 255, 255, 30);
const QColor kText(242, 244, 248);
const QColor kMuted(139, 147, 161);
const QColor kDisabled(104, 110, 122);
const QColor kDanger(255, 107, 107);
const QColor kAccent(96, 160, 255);
const QColor kSeparator(255, 255, 255, 24);
const QColor kCompactAccent(176, 213, 255);
const QColor kCompactMuted(184, 198, 218);
const QColor kCompactDivider(159, 183, 220, 76);

int px(float value) { return (int)std::lround(value); }

// All sizes of one menu at one UI scale (1.0 = 96 DPI).
struct Metrics
{
    float s;
    int pad, row, radius, gap, shadow, header, separator, iconX, icon, textX, menuW, sideW;
    explicit Metrics(float scale)
        : s(scale), pad(px(6 * scale)), row(px(40 * scale)), radius(px(11 * scale)), gap(px(8 * scale)),
          shadow(px(12 * scale)), header(px(36 * scale)), separator(px(9 * scale)), iconX(px(16 * scale)),
          icon(px(18 * scale)), textX(px(46 * scale)), menuW(px(312 * scale)), sideW(px(300 * scale)) {}
    int rowHeight(const BeamBar::Button& b, bool first) const { return row + (b.separator && !first ? separator : 0); }
};

float fitScale(float scale, int width, int height)
{
    // Small windows and high DPI must still keep the entire menu reachable.
    return SDL_max(0.5f, SDL_min(scale, SDL_min(width / 340.0f, height / 230.0f)));
}

// 24x24 line icons in the style of common UI icon sets, drawn at any size.
void drawIcon(QPainter& p, int icon, const QRectF& box, const QColor& color, float scale)
{
    if (icon == BeamBar::IconNone) return;
    p.save();
    p.translate(box.topLeft());
    p.scale(box.width() / 24.0, box.height() / 24.0);
    // The painter is scaled to a 24-unit grid; keep the on-screen stroke at 1.8 px per UI scale.
    QPen pen(color, 1.8 * scale * 24.0 / box.width(), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);
    auto eye = [&] {
        QPainterPath path;
        path.moveTo(2, 12); path.quadTo(12, 3, 22, 12); path.quadTo(12, 21, 2, 12);
        p.drawPath(path);
        p.drawEllipse(QPointF(12, 12), 3, 3);
    };
    auto monitor = [&](bool dashed) {
        if (dashed) { QPen d = pen; d.setDashPattern({2.0, 2.0}); p.setPen(d); }
        p.drawRoundedRect(QRectF(3, 4, 18, 12), 1.8, 1.8);
        p.setPen(pen);
        p.drawLine(QPointF(12, 16), QPointF(12, 20));
        p.drawLine(QPointF(8, 20), QPointF(16, 20));
    };
    auto arrowHead = [&](QPointF tip, QPointF a, QPointF b) {
        p.drawPolyline(QPolygonF({a, tip, b}));
    };
    switch (icon) {
    case BeamBar::IconHide:
        eye(); p.drawLine(QPointF(4, 20), QPointF(20, 4)); break;
    case BeamBar::IconShow:
    case BeamBar::IconViewOnly:
        eye(); break;
    case BeamBar::IconFullscreen:
        p.drawPolyline(QPolygonF({{4, 9}, {4, 4}, {9, 4}}));
        p.drawPolyline(QPolygonF({{15, 4}, {20, 4}, {20, 9}}));
        p.drawPolyline(QPolygonF({{20, 15}, {20, 20}, {15, 20}}));
        p.drawPolyline(QPolygonF({{9, 20}, {4, 20}, {4, 15}}));
        break;
    case BeamBar::IconWindowed:
        p.drawPolyline(QPolygonF({{9, 4}, {9, 9}, {4, 9}}));
        p.drawPolyline(QPolygonF({{15, 4}, {15, 9}, {20, 9}}));
        p.drawPolyline(QPolygonF({{20, 15}, {15, 15}, {15, 20}}));
        p.drawPolyline(QPolygonF({{4, 15}, {9, 15}, {9, 20}}));
        break;
    case BeamBar::IconSound:
    case BeamBar::IconSoundOff:
        p.drawPolygon(QPolygonF({{3, 9.5}, {7, 9.5}, {12, 5}, {12, 19}, {7, 14.5}, {3, 14.5}}));
        if (icon == BeamBar::IconSound) {
            p.drawArc(QRectF(10, 8, 8, 8), -50 * 16, 100 * 16);
            p.drawArc(QRectF(8, 4.5, 15, 15), -50 * 16, 100 * 16);
        } else {
            p.drawLine(QPointF(16, 9.5), QPointF(21, 14.5));
            p.drawLine(QPointF(21, 9.5), QPointF(16, 14.5));
        }
        break;
    case BeamBar::IconScreens:
        p.drawRoundedRect(QRectF(6, 2.5, 15, 10), 1.5, 1.5);
        p.drawRoundedRect(QRectF(3, 7, 15, 10), 1.5, 1.5);
        p.drawLine(QPointF(10.5, 17), QPointF(10.5, 20.5));
        p.drawLine(QPointF(7, 20.5), QPointF(14, 20.5));
        break;
    case BeamBar::IconScreen: monitor(false); break;
    case BeamBar::IconVirtualScreen:
        monitor(true);
        p.drawLine(QPointF(12, 7.5), QPointF(12, 12.5));
        p.drawLine(QPointF(9.5, 10), QPointF(14.5, 10));
        break;
    case BeamBar::IconPip:
        p.drawRoundedRect(QRectF(3, 5, 18, 14), 2, 2);
        p.setBrush(color);
        p.drawRoundedRect(QRectF(12, 12, 6.5, 4.5), 1, 1);
        break;
    case BeamBar::IconSwap:
        p.drawLine(QPointF(5, 8), QPointF(19, 8)); arrowHead({19, 8}, {16, 5}, {16, 11});
        p.drawLine(QPointF(19, 16), QPointF(5, 16)); arrowHead({5, 16}, {8, 13}, {8, 19});
        break;
    case BeamBar::IconDetach:
        p.drawPolyline(QPolygonF({{11, 5}, {5, 5}, {5, 19}, {19, 19}, {19, 13}}));
        p.drawLine(QPointF(11, 13), QPointF(20, 4)); arrowHead({20, 4}, {14, 4}, {20, 10});
        break;
    case BeamBar::IconClose:
        p.drawLine(QPointF(6, 6), QPointF(18, 18)); p.drawLine(QPointF(18, 6), QPointF(6, 18)); break;
    case BeamBar::IconWindow:
        p.drawPolyline(QPolygonF({{8, 7}, {8, 4}, {21, 4}, {21, 14}, {17, 14}}));
        p.drawRoundedRect(QRectF(3, 9, 14, 11), 1.5, 1.5);
        break;
    case BeamBar::IconControl:
        p.drawRoundedRect(QRectF(7, 3, 10, 18), 5, 5);
        p.drawLine(QPointF(12, 7), QPointF(12, 10));
        break;
    case BeamBar::IconStats:
        p.drawLine(QPointF(5, 20), QPointF(5, 13));
        p.drawLine(QPointF(12, 20), QPointF(12, 8));
        p.drawLine(QPointF(19, 20), QPointF(19, 4));
        break;
    case BeamBar::IconDisconnect:
        p.drawPolyline(QPolygonF({{13, 4}, {5, 4}, {5, 20}, {13, 20}}));
        p.drawLine(QPointF(10, 12), QPointF(21, 12)); arrowHead({21, 12}, {17, 8}, {17, 16});
        break;
    case BeamBar::IconPen:
        p.drawPolygon(QPolygonF({{5, 15}, {15, 5}, {19, 9}, {9, 19}, {4, 20}}));
        p.drawLine(QPointF(13, 7), QPointF(17, 11)); break;
    case BeamBar::IconSettings: {
        QPolygonF gear;
        for (int i = 0; i < 32; ++i) {
            const double angle = (i+.5)*3.141592653589793/16;
            const double radius = (i%4 == 1 || i%4 == 2) ? 10 : 7.6;
            gear << QPointF(12+std::cos(angle)*radius, 12+std::sin(angle)*radius);
        }
        p.drawPolygon(gear); p.drawEllipse(QPointF(12, 12), 3.2, 3.2); break;
    }
    case BeamBar::IconPin:
        p.drawPolyline(QPolygonF({{7, 4}, {17, 4}, {15, 8}, {15, 12}, {18, 15}, {6, 15}, {9, 12}, {9, 8}, {7, 4}}));
        p.drawLine(QPointF(12, 15), QPointF(12, 21)); break;
    case BeamBar::IconEraser:
        p.drawPolygon(QPolygonF({{4, 14}, {14, 4}, {21, 11}, {12, 20}, {10, 20}}));
        p.drawLine(QPointF(9, 9), QPointF(16, 16)); p.drawLine(QPointF(10, 20), QPointF(21, 20)); break;
    case BeamBar::IconBack:
        p.drawPolyline(QPolygonF({{15, 5}, {8, 12}, {15, 19}})); break;
    default: break;
    }
    p.restore();
}

}

BeamBar::BeamBar()
    : m_Icon(256, 256, QImage::Format_ARGB32_Premultiplied)
{
    m_Icon.fill(Qt::transparent);
    QPainter painter(&m_Icon);
    QSvgRenderer icon(QStringLiteral(":/res/moonlight.svg"));
    icon.render(&painter);
}

BeamBar::~BeamBar() = default;

QString BeamBar::fontFamily()
{
    if (!m_FontLoaded) {
        // The launcher has no text. Register the menu font only on first expansion, once per process.
        m_FontLoaded = true;
        static QString registered;
        static bool tried = false;
        if (!tried) {
            tried = true;
            const QByteArray data = Overlay::OverlayManager::readUiFontData();
            const int id = data.isEmpty() ? -1 : QFontDatabase::addApplicationFontFromData(data);
            if (id >= 0) registered = QFontDatabase::applicationFontFamilies(id).value(0);
        }
        m_FontFamily = registered.isEmpty() ? QStringLiteral("Segoe UI") : registered;
    }
    return m_FontFamily;
}

int BeamBar::launcherSize(float scale, int maxWidth, int maxHeight, int sizePercent)
{
    // Adapts to the window: see BeamOverlayDrag::launcherSize (shared with hit testing tests).
    return BeamOverlayDrag::launcherSize(scale, maxWidth, maxHeight, sizePercent);
}

bool BeamBar::launcherUnchanged(int size, int hoverIndex) const
{
    return size > 0 && m_LastLauncherSize == size && m_LastLauncherHovered == (hoverIndex == 0);
}

const QImage& BeamBar::tileImage(int size)
{
    if (m_Tile.width() != size) {
        // Opaque tile with the logo, scaled from the SVG raster once per size.
        m_Tile = QImage(size, size, QImage::Format_ARGB32_Premultiplied);
        m_Tile.fill(Qt::transparent);
        QPainter p(&m_Tile);
        p.setRenderHint(QPainter::Antialiasing);
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        const QRectF body(0.5, 0.5, size - 1.0, size - 1.0);
        const qreal radius = size * 0.22;
        p.setPen(QPen(QColor(0, 0, 0, 40), 1));
        p.setBrush(QColor(255, 255, 255));
        p.drawRoundedRect(body, radius, radius);
        const qreal padding = size * 0.16;
        p.drawImage(QRectF(padding, padding, size - 2 * padding, size - 2 * padding), m_Icon);
    }
    return m_Tile;
}

const QImage& BeamBar::panelImage(int width, int height, int radius, int shadow, float scale)
{
    for (const Panel& panel : m_Panels)
        if (panel.width == width && panel.height == height && panel.radius == radius && panel.shadow == shadow && panel.scale == scale)
            return panel.image;
    // Soft drop shadow and the rounded dark panel, drawn once per panel size.
    QImage image(width + 2 * shadow, height + 2 * shadow, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    {
        QPainter p(&image);
        p.setRenderHint(QPainter::Antialiasing);
        const QRectF body(shadow, shadow, width, height);
        p.setPen(Qt::NoPen);
        for (int i = 4; i >= 1; --i) {
            const qreal grow = shadow * i / 4.0;
            p.setBrush(QColor(0, 0, 0, 8 + (4 - i) * 4));
            p.drawRoundedRect(body.adjusted(-grow, -grow + scale * 2, grow, SDL_min(grow + scale * 3, (qreal)shadow)),
                              radius + grow, radius + grow);
        }
        p.setBrush(kPanel);
        p.setPen(QPen(kBorder, 1));
        p.drawRoundedRect(body.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
    }
    if (m_Panels.size() >= 4) m_Panels.removeFirst();
    m_Panels.append({width, height, radius, shadow, scale, image});
    return m_Panels.last().image;
}

const QImage& BeamBar::compactPanelImage(int width, int height, int radius, int shadow, float scale)
{
    for (const auto& panel : m_CompactPanels)
        if (panel.width == width && panel.height == height && panel.radius == radius && panel.shadow == shadow && panel.scale == scale)
            return panel.image;
    QImage image(width+2*shadow, height+2*shadow, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    const QRectF body(shadow+.5, shadow+.5, width-1, height-1);
    for (int i = 4; i > 0; --i) {
        const qreal grow = shadow*i/4.0;
        painter.setBrush(QColor(0, 0, 0, 8+(4-i)*5));
        painter.drawRoundedRect(body.adjusted(-grow, -grow+scale*2, grow, grow), radius+grow, radius+grow);
    }
    painter.setPen(QPen(QColor(147, 174, 218, 125), std::max(1.0f, scale*.75f)));
    QLinearGradient background(body.topLeft(), body.bottomLeft());
    background.setColorAt(0, QColor(26, 37, 56));
    background.setColorAt(1, QColor(12, 19, 32));
    painter.setBrush(background);
    painter.drawRoundedRect(body, radius, radius);
    painter.end();
    if (m_CompactPanels.size() >= 4) m_CompactPanels.removeFirst();
    m_CompactPanels.append({width, height, radius, shadow, scale, image});
    return m_CompactPanels.last().image;
}

const QImage& BeamBar::compactIconImage(int icon, int size, const QColor& color, float scale)
{
    for (const auto& cached : m_CompactIcons)
        if (cached.icon == icon && cached.size == size && cached.color == color.rgba() && cached.scale == scale)
            return cached.image;
    QImage image(size, size, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image); painter.setRenderHint(QPainter::Antialiasing);
    drawIcon(painter, icon, QRectF(0, 0, size, size), color, scale * 1.2f);
    painter.end();
    if (m_CompactIcons.size() >= 64) m_CompactIcons.removeFirst();
    m_CompactIcons.append({icon, size, color.rgba(), scale, image});
    return m_CompactIcons.last().image;
}

SDL_Surface* BeamBar::renderCompact(QVector<Button>& buttons, int primaryCount, int hoverIndex, int popupOwner,
                                  float scale, int windowWidth, int windowHeight, bool bottom,
                                  int& scrollRow, SDL_Point& origin, SDL_Rect& body, SDL_Rect& popupBody, float opacity,
                                  int position, bool automatic, int sizePercent, int marginPercent)
{
    using BeamCompactLayout::Rect;
    for (auto& button : buttons) button.rect = {};
    origin = {}; body = {}; popupBody = {};
    if (primaryCount < 1 || primaryCount > buttons.size() || !std::isfinite(opacity)) return nullptr;
    const auto layout = position < 0 ? BeamCompactLayout::anchored(scale, windowWidth, windowHeight, primaryCount, bottom)
        : BeamCompactLayout::configured(scale, windowWidth, windowHeight, primaryCount, position, automatic, sizePercent, marginPercent);
    if (layout.buttons.empty()) return nullptr;
    m_LastLauncherSize = 0;
    const float s = layout.scale;
    const int shadow = std::max(1, px(8*s)), radius = std::max(2, px(14*s)), pad = std::max(1, px(8*s));
    const int rowHeight = std::max(1, px(36*s)), separator = std::max(1, px(8*s)), header = std::max(1, px(28*s));
    const auto heightFor = [&](int i) { return buttons[i].sliderValue >= 0 ? std::max(1, px(60*s)) : rowHeight; };
    const auto rect = [](const Rect& r) { return QRect(r.x, r.y, r.w, r.h); };
    QVector<QRect> rows(buttons.size());
    for (int i = 0; i < primaryCount; ++i) rows[i] = rect(layout.buttons[i]);
    const int popupCount = buttons.size()-primaryCount;
    const bool popupActive = popupCount > 0 && popupOwner >= 0 && popupOwner < primaryCount;
    QRect popup, tip;
    QFont font(fontFamily()); font.setPixelSize(std::max(9, px(13*s))); font.setWeight(QFont::DemiBold);
    const QFontMetrics metrics(font);
    if (popupActive) {
        int desiredHeight = 2*pad+header;
        for (int i = primaryCount; i < buttons.size(); ++i)
            desiredHeight += heightFor(i)+(buttons[i].separator && i > primaryCount ? separator : 0);
        popup = rect(BeamCompactLayout::popup(layout, popupOwner, windowWidth, windowHeight, px(282*s), desiredHeight));
        if (popup.height() < 2*pad+header+rowHeight) popup = {};
        scrollRow = std::clamp(scrollRow, 0, popupCount-1);
        int cursor = popup.y()+pad+header;
        for (int i = primaryCount+scrollRow; !popup.isEmpty() && i < buttons.size(); ++i) {
            const int gap = i > primaryCount+scrollRow && buttons[i].separator ? separator : 0;
            if (cursor+gap+heightFor(i) > popup.y()+popup.height()-pad) break;
            cursor += gap;
            rows[i] = QRect(popup.x()+pad, cursor, popup.width()-2*pad, heightFor(i));
            cursor += heightFor(i);
        }
    } else {
        scrollRow = 0;
        if (hoverIndex >= 0 && hoverIndex < primaryCount) {
            const QString text = buttons[hoverIndex].label;
            const int wanted = std::max(px(100*s), metrics.horizontalAdvance(text)+2*pad);
            tip = rect(BeamCompactLayout::popup(layout, hoverIndex, windowWidth, windowHeight,
                                               wanted, px(34*s)));
            if (tip.height() < metrics.height()+2) tip = {};
        }
    }
    QRect bounds = rect(layout.body);
    if (!popup.isEmpty()) bounds = bounds.united(popup);
    if (!tip.isEmpty()) bounds = bounds.united(tip);
    bounds = bounds.adjusted(-shadow, -shadow, shadow, shadow).intersected(QRect(0, 0, windowWidth, windowHeight));
    if (bounds.isEmpty()) return nullptr;
    SDL_Surface* surface = SDL_CreateRGBSurfaceWithFormat(0, bounds.width(), bounds.height(), 32, SDL_PIXELFORMAT_ARGB8888);
    if (!surface) return nullptr;
    SDL_FillRect(surface, nullptr, 0);
    QImage image((uchar*)surface->pixels, surface->w, surface->h, surface->pitch, QImage::Format_ARGB32_Premultiplied);
    QPainter painter(&image); painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    painter.setOpacity(std::clamp(opacity, 0.0f, 1.0f));
    painter.translate(-bounds.topLeft());
    painter.drawImage(QPoint(layout.body.x-shadow, layout.body.y-shadow), compactPanelImage(layout.body.w, layout.body.h, radius, shadow, s));
    const QRect logo = rect(layout.logo);
    painter.setPen(QPen(QColor(95, 149, 231, 135), std::max(1.0f, s*.7f)));
    painter.setBrush(QColor(24, 47, 84));
    painter.drawRoundedRect(QRectF(logo).adjusted(.5, .5, -.5, -.5), px(10*s), px(10*s));
    const int logoInset = px(6*s);
    painter.drawImage(logo.adjusted(logoInset, logoInset, -logoInset, -logoInset), m_Icon);
    const int brandDivider = (logo.right() + rows.front().left()) / 2;
    painter.setPen(QPen(kCompactDivider, std::max(1.0f, s*.7f)));
    painter.drawLine(brandDivider, logo.top()+px(6*s), brandDivider, logo.bottom()-px(6*s));
    const auto paintIcon = [&](int icon, const QRect& target, QColor color, int pixels = 0) {
        const int size = pixels ? pixels : std::max(1, px(21*s));
        painter.drawImage(QPoint(target.center().x()-size/2, target.center().y()-size/2), compactIconImage(icon, size, color, s));
    };
    for (int i = 0; i < primaryCount; ++i) {
        const auto& button = buttons[i]; const QRect target = rows[i];
        const bool hovered = i == hoverIndex, opened = i == popupOwner && popupActive;
        const QColor color = !button.enabled ? kMuted : button.danger ? kDanger : button.active ? kCompactAccent : kText;
        if (button.enabled && (button.active || hovered || opened)) {
            painter.setPen(QPen(button.danger ? QColor(246, 109, 120, 115) : kCompactDivider, std::max(1.0f, s*.7f)));
            painter.setBrush(button.danger ? QColor(79, 37, 50) :
                             button.active ? QColor(45, 84, 147) : QColor(53, 67, 91));
            painter.drawRoundedRect(QRectF(target).adjusted(1, 1, -1, -1), px(9*s), px(9*s));
        }
        paintIcon(button.icon, target, color);
        if (button.active) {
            painter.setPen(Qt::NoPen); painter.setBrush(color);
            painter.drawEllipse(QPointF(target.center().x(), target.bottom()-px(3*s)), std::max(1.0f, 1.3f*s), std::max(1.0f, 1.3f*s));
        }
        if (button.submenu) {
            painter.setPen(QPen(color, std::max(1.0f, 1.2f*s), Qt::SolidLine, Qt::RoundCap));
            const QPointF arrow(target.right()-px(5*s), target.bottom()-px(6*s));
            painter.drawPolyline(QPolygonF({arrow+QPointF(-2*s, -s), arrow+QPointF(0, s), arrow+QPointF(2*s, -s)}));
        }
        if (button.separator && i > 0) {
            painter.setPen(QPen(kCompactDivider, std::max(1.0f, s*.7f)));
            painter.drawLine(target.left()-px(2*s), target.top()+px(9*s), target.left()-px(2*s), target.bottom()-px(9*s));
        }
    }
    if (!popup.isEmpty()) {
        painter.drawImage(popup.topLeft()-QPoint(shadow, shadow), compactPanelImage(popup.width(), popup.height(), px(12*s), shadow, s));
        QFont titleFont = font; titleFont.setWeight(QFont::Bold);
        painter.setFont(titleFont); painter.setPen(kText);
        const QRect titleBox(popup.x()+2*pad, popup.y()+pad, popup.width()-4*pad, header);
        painter.drawText(titleBox, Qt::AlignVCenter, elidedLabel(QFontMetrics(titleFont), titleFont.key(), buttons[popupOwner].label, titleBox.width()));
        painter.setPen(QPen(kCompactDivider, std::max(1.0f, s*.7f)));
        painter.drawLine(popup.left()+pad, titleBox.bottom(), popup.right()-pad, titleBox.bottom());
        painter.setFont(font);
        for (int i = primaryCount; i < buttons.size(); ++i) {
            if (rows[i].isEmpty()) continue;
            const auto& button = buttons[i]; const QRect target = rows[i];
            const QColor color = !button.enabled ? kMuted : button.danger ? kDanger : button.active ? kCompactAccent : kText;
            if (i == hoverIndex || button.open) {
                painter.setPen(Qt::NoPen); painter.setBrush(button.danger ? QColor(79, 37, 50) : QColor(53, 67, 91));
                painter.drawRoundedRect(target, px(7*s), px(7*s));
            }
            if (button.separator && i > primaryCount+scrollRow) {
                painter.setPen(QPen(kSeparator, std::max(1.0f, s*.7f)));
                painter.drawLine(target.left()+pad, target.top()-separator/2, target.right()-pad, target.top()-separator/2);
            }
            if (button.sliderValue >= 0) {
                painter.setPen(color);
                const int inset = BeamCompactLayout::sliderInset(target.width());
                const QRect label = target.adjusted(inset, 0, -inset, -target.height()/2);
                painter.drawText(label, Qt::AlignVCenter, elidedLabel(metrics, font.key(), button.label, label.width()));
                const int left = target.x()+inset, right = target.x()+target.width()-inset;
                const int y = target.y()+target.height()*3/4;
                const int knob = left+(right-left)*std::clamp(button.sliderValue, 0, 100)/100;
                painter.setPen(QPen(kCompactDivider, std::max(2.0f, 3*s), Qt::SolidLine, Qt::RoundCap));
                painter.drawLine(left, y, right, y);
                painter.setPen(QPen(kCompactAccent, std::max(2.0f, 3*s), Qt::SolidLine, Qt::RoundCap));
                painter.drawLine(left, y, knob, y);
                painter.setPen(Qt::NoPen); painter.setBrush(kCompactAccent);
                painter.drawEllipse(QPointF(knob,y), std::max(3.0f,5*s), std::max(3.0f,5*s));
                continue;
            }
            const QRect iconBox(target.left()+px(2*s), target.top(), px(30*s), target.height());
            paintIcon(button.icon, iconBox, color, std::max(1, px(17*s)));
            const int textLeft = target.left()+px(36*s), tail = px(26*s);
            const QRect textBox(textLeft, target.top(), std::max(0, target.right()-textLeft-tail), target.height());
            painter.setPen(color);
            painter.drawText(textBox, Qt::AlignVCenter, elidedLabel(metrics, font.key(), button.label, textBox.width()));
            if (button.active) {
                const QPointF center(target.right()-px(13*s), target.center().y());
                painter.setPen(QPen(color, std::max(1.0f, 1.7f*s), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                painter.drawPolyline(QPolygonF({center+QPointF(-4*s, 0), center+QPointF(-s, 3*s), center+QPointF(5*s, -3*s)}));
            } else if (button.submenu) paintIcon(IconBack, QRect(target.right()-px(23*s), target.top(), px(23*s), target.height()), color, px(12*s));
        }
        painter.setPen(QPen(kCompactMuted, std::max(1.0f, 1.2f*s), Qt::SolidLine, Qt::RoundCap));
        if (scrollRow > 0) {
            const QPointF center(popup.right()-pad, popup.top()+pad+header/2);
            painter.drawPolyline(QPolygonF({center+QPointF(-2*s, s), center+QPointF(0, -s), center+QPointF(2*s, s)}));
        }
        const bool more = buttons.size() > primaryCount && rows.last().isEmpty();
        if (more) {
            const QPointF center(popup.center().x(), popup.bottom()-std::max(1, pad/2));
            painter.drawPolyline(QPolygonF({center+QPointF(-2*s, -s), center+QPointF(0, s), center+QPointF(2*s, -s)}));
        }
    } else if (!tip.isEmpty()) {
        painter.drawImage(tip.topLeft()-QPoint(shadow, shadow), compactPanelImage(tip.width(), tip.height(), px(8*s), shadow, s));
        painter.setFont(font); painter.setPen(kText);
        const QRect textBox = tip.adjusted(pad, 0, -pad, 0);
        painter.drawText(textBox, Qt::AlignCenter, elidedLabel(metrics, font.key(), buttons[hoverIndex].label, textBox.width()));
    }
    painter.end();
    origin = {bounds.x(), bounds.y()};
    const auto relative = [&](const QRect& r) { return SDL_Rect{r.x()-bounds.x(), r.y()-bounds.y(), r.width(), r.height()}; };
    body = relative(rect(layout.body));
    if (!popup.isEmpty()) popupBody = relative(popup);
    for (int i = 0; i < buttons.size(); ++i) if (!rows[i].isEmpty()) buttons[i].rect = relative(rows[i]);
    return surface;
}

void BeamBar::paintTile(QImage& image, const QRect& rect, int opacityPercent, bool shadow)
{
    // The cached tile is opaque; its alpha is scaled once, so the logo never shows the tile through it.
    const QImage& tile = tileImage(rect.width());
    QPainter p(&image);
    p.setRenderHint(QPainter::Antialiasing);
    if (shadow) {
        p.setPen(Qt::NoPen);
        const qreal s = rect.width() / 48.0;
        for (int i = 3; i >= 1; --i) {
            p.setBrush(QColor(0, 0, 0, 22 + (3 - i) * 10));
            p.drawRoundedRect(QRectF(rect).adjusted(-2 * i * s, -2 * i * s + 2 * s, 2 * i * s, 2 * i * s + 3 * s),
                              rect.width() * 0.22 + 2 * i * s, rect.width() * 0.22 + 2 * i * s);
        }
    }
    p.setOpacity(opacityPercent / 100.0);
    p.drawImage(rect.topLeft(), tile);
}

SDL_Surface* BeamBar::renderLauncher(int size, bool hovered)
{
    if (size <= 0) return nullptr;
    SDL_Surface* surface = SDL_CreateRGBSurfaceWithFormat(0, size, size, 32, SDL_PIXELFORMAT_ARGB8888);
    if (surface == nullptr) return nullptr;
    SDL_FillRect(surface, nullptr, 0);
    QImage image((uchar*)surface->pixels, size, size, surface->pitch, QImage::Format_ARGB32);
    paintTile(image, QRect(0, 0, size, size), hovered ? 100 : 80, false);
    m_LastLauncherSize = size;
    m_LastLauncherHovered = hovered;
    return surface;
}

bool BeamBar::sidePanelFits(float scale, int windowWidth, int windowHeight, SDL_Point button, int buttonSize, int rows)
{
    const Metrics m(fitScale(scale, windowWidth, windowHeight));
    const int needed = SDL_min(m.menuW, windowWidth) + m.gap + m.sideW;
    const bool beside = button.x + buttonSize + m.gap + needed <= windowWidth || button.x - m.gap - needed >= 0;
    return beside && 2 * m.pad + rows * (m.row + m.separator) <= windowHeight;
}

QString BeamBar::elidedLabel(const QFontMetrics& metrics, const QString& fontKey, const QString& text, int width)
{
    // Hover changes the highlight, not the text layout. Keep a small FIFO cache
    // keyed by the complete font, available width and text; resizing/DPI/labels
    // cannot reuse an obsolete result. Unusually long remote labels bypass it.
    for (const auto& label : m_Labels)
        if (label.width == width && label.fontKey == fontKey && label.text == text) return label.value;
    const QString value = metrics.elidedText(text, Qt::ElideRight, width);
    if (text.size() <= 256) {
        if (m_Labels.size() == 64) m_Labels.removeFirst();
        m_Labels.append({fontKey, text, value, width});
    }
    return value;
}

SDL_Surface* BeamBar::renderMenu(QVector<Button>& buttons, int hoverIndex, float scale,
                                 int windowWidth, int windowHeight, SDL_Point button, int buttonSize,
                                 const QString& caption, const QString& hint, int& scrollRow,
                                 SDL_Point& origin, SDL_Rect& tile)
{
    m_LastLauncherSize = 0;
    if (buttons.isEmpty() || windowWidth <= 0 || windowHeight <= 0) return nullptr;
    const Metrics m(fitScale(scale, windowWidth, windowHeight));
    for (auto& b : buttons) b.rect = {};

    QVector<int> menuRows, sideRows;
    for (int i = 0; i < buttons.size(); ++i) (buttons[i].panel ? sideRows : menuRows).append(i);

    // Menu panel: scroll when taller than the window; rows keep their separators.
    const int menuW = SDL_min(m.menuW, windowWidth);
    const int available = windowHeight - m.header - 2 * m.pad;
    int maxStart = menuRows.size();
    for (int used = 0; maxStart > 0;) {
        const int height = m.rowHeight(buttons[menuRows[maxStart - 1]], maxStart - 1 == 0);
        if (used + height > available && used > 0) break;
        used += height; --maxStart;
    }
    scrollRow = SDL_clamp(scrollRow, 0, SDL_max(0, maxStart));
    int menuH = m.header + 2 * m.pad;
    int visibleEnd = scrollRow;
    for (int used = 0; visibleEnd < menuRows.size(); ++visibleEnd) {
        const int height = m.rowHeight(buttons[menuRows[visibleEnd]], visibleEnd == scrollRow);
        if (used + height > available && used > 0) break;
        used += height; menuH += height;
    }
    int sideH = 2 * m.pad;
    for (int i = 0; i < sideRows.size(); ++i) sideH += m.rowHeight(buttons[sideRows[i]], i == 0);
    const bool side = !sideRows.isEmpty() && sideH <= windowHeight;

    // Beside the tile: towards the wider half of the window, else wherever it fits, else below.
    const QRect tileRect(button.x, button.y, buttonSize, buttonSize);
    const int needed = menuW + (side ? m.gap + m.sideW : 0);
    const bool rightOk = tileRect.right() + 1 + m.gap + needed <= windowWidth;
    const bool leftOk = tileRect.left() - m.gap - needed >= 0;
    const bool preferRight = tileRect.center().x() <= windowWidth / 2;
    QRect menu, sidePanel;
    int direction = 0;
    if (rightOk && (preferRight || !leftOk)) direction = 1;
    else if (leftOk) direction = -1;
    if (direction != 0) {
        const int x = direction > 0 ? tileRect.right() + 1 + m.gap : tileRect.left() - m.gap - menuW;
        menu = QRect(x, SDL_clamp(tileRect.top(), 0, SDL_max(0, windowHeight - menuH)), menuW, menuH);
    } else {
        int y = tileRect.bottom() + 1 + m.gap;
        if (y + menuH > windowHeight) y = tileRect.top() - m.gap - menuH;
        menu = QRect(SDL_clamp(tileRect.left(), 0, SDL_max(0, windowWidth - menuW)),
                     SDL_clamp(y, 0, SDL_max(0, windowHeight - menuH)), menuW, menuH);
    }

    // Row rectangles in window coordinates first; the surface origin is known afterwards.
    QVector<QRect> rows(buttons.size());
    int y = menu.top() + m.header + m.pad;
    for (int r = scrollRow; r < visibleEnd; ++r) {
        const int index = menuRows[r];
        if (buttons[index].separator && r != scrollRow) y += m.separator;
        rows[index] = QRect(menu.left() + m.pad, y, menu.width() - 2 * m.pad, m.row);
        y += m.row;
    }
    if (side) {
        int anchor = menu.top();
        for (int index : menuRows) if (buttons[index].open && !rows[index].isNull()) anchor = rows[index].top() - m.pad;
        int sideX = direction < 0 ? menu.left() - m.gap - m.sideW : menu.right() + 1 + m.gap;
        if (direction == 0) sideX = menu.right() + 1 + m.gap + m.sideW <= windowWidth ? menu.right() + 1 + m.gap
                                                                                        : menu.left() - m.gap - m.sideW;
        if (sideX >= 0 && sideX + m.sideW <= windowWidth) {
            sidePanel = QRect(sideX, SDL_clamp(anchor, 0, SDL_max(0, windowHeight - sideH)), m.sideW, sideH);
            int sy = sidePanel.top() + m.pad;
            for (int i = 0; i < sideRows.size(); ++i) {
                if (buttons[sideRows[i]].separator && i) sy += m.separator;
                rows[sideRows[i]] = QRect(sidePanel.left() + m.pad, sy, sidePanel.width() - 2 * m.pad, m.row);
                sy += m.row;
            }
        }
    }

    QRect bounds = tileRect.united(menu.adjusted(-m.shadow, -m.shadow, m.shadow, m.shadow));
    if (!sidePanel.isNull()) bounds = bounds.united(sidePanel.adjusted(-m.shadow, -m.shadow, m.shadow, m.shadow));
    bounds = bounds.intersected(QRect(0, 0, windowWidth, windowHeight));
    SDL_Surface* surface = SDL_CreateRGBSurfaceWithFormat(0, bounds.width(), bounds.height(), 32, SDL_PIXELFORMAT_ARGB8888);
    if (surface == nullptr) return nullptr;
    SDL_FillRect(surface, nullptr, 0);
    origin = {bounds.left(), bounds.top()};
    tile = {tileRect.left() - bounds.left(), tileRect.top() - bounds.top(), tileRect.width(), tileRect.height()};
    for (int i = 0; i < buttons.size(); ++i) {
        if (rows[i].isNull()) continue;
        buttons[i].rect = {rows[i].left() - bounds.left(), rows[i].top() - bounds.top(), rows[i].width(), rows[i].height()};
    }

    // QPainter's fast path paints premultiplied pixels straight into the (cleared) surface.
    // The menu is dark: for its black shadows and near-opaque dark panels premultiplied and
    // straight alpha are the same colour, so only the light launcher tile is converted below.
    QImage canvas((uchar*)surface->pixels, bounds.width(), bounds.height(), surface->pitch,
                  QImage::Format_ARGB32_Premultiplied);
    {
        QPainter p(&canvas);
        p.setRenderHint(QPainter::Antialiasing);
        p.setRenderHint(QPainter::TextAntialiasing);
        p.translate(-bounds.left(), -bounds.top());
        const QString family = fontFamily();
        QFont labelFont(family); labelFont.setPixelSize(px(15 * m.s)); labelFont.setWeight(QFont::DemiBold);
        QFont smallFont(family); smallFont.setPixelSize(px(12.5f * m.s)); smallFont.setWeight(QFont::Normal);
        const QFontMetrics labelMetrics(labelFont), smallMetrics(smallFont);
        const QString labelKey = labelFont.key(), smallKey = smallFont.key();

        p.drawImage(menu.topLeft() - QPoint(m.shadow, m.shadow), panelImage(menu.width(), menu.height(), m.radius, m.shadow, m.s));
        if (!sidePanel.isNull())
            p.drawImage(sidePanel.topLeft() - QPoint(m.shadow, m.shadow),
                        panelImage(sidePanel.width(), sidePanel.height(), m.radius, m.shadow, m.s));
        // Header: what is streamed, and the shortcut that opens this menu.
        p.setFont(smallFont); p.setPen(kMuted);
        const QRect headerText(menu.left() + m.iconX, menu.top(), menu.width() - 2 * m.iconX, m.header);
        const int hintW = hint.isEmpty() ? 0 : smallMetrics.horizontalAdvance(hint);
        p.drawText(headerText.adjusted(0, 0, -(hintW ? hintW + m.gap : 0), 0), Qt::AlignLeft | Qt::AlignVCenter,
                   elidedLabel(smallMetrics, smallKey, caption, headerText.width() - (hintW ? hintW + m.gap : 0)));
        if (hintW && hintW < headerText.width() / 2) p.drawText(headerText, Qt::AlignRight | Qt::AlignVCenter, hint);
        p.setPen(QPen(kSeparator, 1));
        p.drawLine(QPointF(menu.left() + m.pad, menu.top() + m.header - 0.5), QPointF(menu.right() - m.pad, menu.top() + m.header - 0.5));

        for (int i = 0; i < buttons.size(); ++i) {
            const Button& b = buttons[i];
            const QRect r = rows[i];
            if (r.isNull()) continue;
            const QRect panel = b.panel ? sidePanel : menu;
            if (b.separator && r.top() > panel.top() + (b.panel ? m.pad : m.header + m.pad)) {
                p.setPen(QPen(kSeparator, 1));
                const qreal ly = r.top() - m.separator / 2.0 - 0.5;
                p.drawLine(QPointF(r.left() + m.pad, ly), QPointF(r.right() - m.pad, ly));
            }
            if ((i == hoverIndex && b.enabled) || b.open) {
                p.setPen(Qt::NoPen); p.setBrush(b.open ? kOpen : kHover);
                p.drawRoundedRect(QRectF(r).adjusted(0, 1, 0, -1), 7 * m.s, 7 * m.s);
            }
            const QColor color = !b.enabled ? kDisabled : b.danger ? kDanger : kText;
            const int cy = r.center().y();
            drawIcon(p, b.icon, QRectF(r.left() + m.iconX - m.pad, cy - m.icon / 2.0, m.icon, m.icon), color, m.s);
            // Right side: submenu chevron, check mark and/or a shortcut hint.
            int right = r.right() - px(12 * m.s);
            if (b.submenu) {
                // Points to where the side panel opens.
                p.setPen(Qt::NoPen); p.setBrush(color);
                const qreal h = 5.5 * m.s, w = h * 1.1;
                if (direction < 0) p.drawPolygon(QPolygonF({QPointF(right, cy - h), QPointF(right - w, cy), QPointF(right, cy + h)}));
                else p.drawPolygon(QPolygonF({QPointF(right - w, cy - h), QPointF(right, cy), QPointF(right - w, cy + h)}));
                right -= px(18 * m.s);
            }
            if (b.active) {
                p.setPen(QPen(b.enabled ? kAccent : kDisabled, 2.2 * m.s, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                p.setBrush(Qt::NoBrush);
                const qreal w = 14 * m.s;
                p.drawPolyline(QPolygonF({QPointF(right - w, cy), QPointF(right - w * 0.62, cy + w * 0.36),
                                          QPointF(right, cy - w * 0.42)}));
                right -= px(24 * m.s);
            }
            int labelRight = right;
            if (!b.shortcut.isEmpty()) {
                const int width = smallMetrics.horizontalAdvance(b.shortcut);
                const int labelSpace = right - (r.left() + m.textX - m.pad) - width - px(12 * m.s);
                if (labelSpace >= labelMetrics.horizontalAdvance(b.label) || labelSpace > (r.width() / 2)) {
                    p.setFont(smallFont); p.setPen(b.enabled ? kMuted : kDisabled);
                    p.drawText(QRect(right - width, r.top(), width, r.height()), Qt::AlignRight | Qt::AlignVCenter, b.shortcut);
                    labelRight = right - width - px(12 * m.s);
                }
            }
            p.setFont(labelFont); p.setPen(color);
            const QRect text(r.left() + m.textX - m.pad, r.top(), SDL_max(0, labelRight - (r.left() + m.textX - m.pad)), r.height());
            p.drawText(text, Qt::AlignLeft | Qt::AlignVCenter, elidedLabel(labelMetrics, labelKey, b.label, text.width()));
        }
        // Scroll position of a menu taller than the window.
        if (scrollRow > 0 || visibleEnd < menuRows.size()) {
            const int track = menu.height() - m.header - 2 * m.pad;
            const int count = SDL_max(1, visibleEnd - scrollRow);
            const int thumb = SDL_max(px(8 * m.s), track * count / SDL_max(1, (int)menuRows.size()));
            const int ty = menu.top() + m.header + m.pad + (track - thumb) * scrollRow / SDL_max(1, maxStart);
            p.setPen(Qt::NoPen); p.setBrush(kSeparator);
            p.drawRoundedRect(QRectF(menu.right() - 4 * m.s, ty, 2.5 * m.s, thumb), 1.25 * m.s, 1.25 * m.s);
        }
    }
    // The launcher stays where it was; fully opaque while its menu is open. In windows too
    // small to open the menu beside it, the menu covers it and its rows take the clicks.
    if (menu.intersects(tileRect) || (!sidePanel.isNull() && sidePanel.intersects(tileRect))) tile = {};
    else {
        const QRect area(tile.x, tile.y, tile.w, tile.h);
        paintTile(canvas, area, 100, true);
        // SDL overlays take straight alpha: un-premultiply the tile's soft white edges.
        const QRect edges = area.adjusted(-m.shadow, -m.shadow, m.shadow, m.shadow).intersected(canvas.rect());
        for (int row = edges.top(); row <= edges.bottom(); ++row) {
            auto pixels = (Uint32*)((Uint8*)surface->pixels + row * surface->pitch);
            for (int x = edges.left(); x <= edges.right(); ++x) {
                const Uint32 a = pixels[x] >> 24;
                if (a == 0 || a == 255) continue;
                auto channel = [&](int shift) { return SDL_min(255u, (((pixels[x] >> shift) & 0xFF) * 255 + a / 2) / a); };
                pixels[x] = (a << 24) | (channel(16) << 16) | (channel(8) << 8) | channel(0);
            }
        }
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
