#pragma once
#include <algorithm>
#include <cmath>
#include <optional>

namespace BeamDrawingGeometry {
    struct Point { int x, y; };
    // Remove both the client's video bars and the encoder's monitor-aspect padding.
    inline std::optional<Point> normalize(int x, int y, int windowWidth, int windowHeight,
                                         int streamWidth, int streamHeight,
                                         int monitorWidth, int monitorHeight, bool stretch) {
        if (std::min({windowWidth, windowHeight, streamWidth, streamHeight, monitorWidth, monitorHeight}) <= 1) return {};
        const double outer = std::min(double(windowWidth) / streamWidth, double(windowHeight) / streamHeight);
        const double vw = stretch ? windowWidth : streamWidth * outer;
        const double vh = stretch ? windowHeight : streamHeight * outer;
        const double fit = std::min(double(streamWidth) / monitorWidth, double(streamHeight) / monitorHeight);
        const double w = monitorWidth * fit / streamWidth * vw, h = monitorHeight * fit / streamHeight * vh;
        const double left = (windowWidth - w) / 2, top = (windowHeight - h) / 2;
        if (x < left || y < top || x >= left + w || y >= top + h) return {};
        return Point {std::clamp(int(std::lround((x - left) * 10000 / w)), 0, 10000),
                      std::clamp(int(std::lround((y - top) * 10000 / h)), 0, 10000)};
    }
}
