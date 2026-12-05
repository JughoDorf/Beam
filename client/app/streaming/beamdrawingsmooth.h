#pragma once
#include <QPoint>
#include <QVector>
#include <cmath>

/** Smoothing for drawing strokes: Catmull-Rom spline interpolation between
 * sampled mouse points. This produces a continuous curve that passes through
 * all control points, avoiding the jagged appearance of direct line segments. */
namespace BeamDrawingSmooth {

inline QVector<QPoint> interpolate(const QVector<QPoint>& controls, int segmentsPerInterval = 4)
{
    if (controls.size() < 2) return controls;
    if (controls.size() == 2 || segmentsPerInterval < 1) return controls;

    QVector<QPoint> result;
    result.reserve(controls.size() + (controls.size() - 1) * segmentsPerInterval);
    result.append(controls.first());

    // Catmull-Rom: for each segment [P1, P2], we need P0 and P3 as well.
    // Use endpoint duplication for the first and last segments.
    for (int i = 0; i < controls.size() - 1; ++i) {
        const QPoint p0 = i == 0 ? controls[0] : controls[i - 1];
        const QPoint p1 = controls[i];
        const QPoint p2 = controls[i + 1];
        const QPoint p3 = i + 2 < controls.size() ? controls[i + 2] : controls[i + 1];

        for (int s = 1; s <= segmentsPerInterval; ++s) {
            const float t = s / float(segmentsPerInterval);
            const float t2 = t * t;
            const float t3 = t2 * t;

            // Catmull-Rom matrix coefficients
            const float c0 = -0.5f * t3 + t2 - 0.5f * t;
            const float c1 = 1.5f * t3 - 2.5f * t2 + 1.0f;
            const float c2 = -1.5f * t3 + 2.0f * t2 + 0.5f * t;
            const float c3 = 0.5f * t3 - 0.5f * t2;

            const int x = int(std::lround(c0 * p0.x() + c1 * p1.x() + c2 * p2.x() + c3 * p3.x()));
            const int y = int(std::lround(c0 * p0.y() + c1 * p1.y() + c2 * p2.y() + c3 * p3.y()));

            result.append(QPoint(x, y));
        }
    }

    return result;
}

} // namespace BeamDrawingSmooth
