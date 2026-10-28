// Deterministic moving content for owned loopback network tests. No input,
// capture, display changes, screenshots or connections are performed here.
//
//   beam-network-motion.exe                       960x540 colour blocks at ~60 Hz (default)
//   beam-network-motion.exe --fps 165 --size 1600x900 --noise
//
// --noise scrolls a pre-generated full-entropy image every frame: the encoder sees new detail
// over the whole window (worst case for bitrate), while painting costs only one blit.
#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QRandomGenerator>
#include <QRegion>
#include <QSaveFile>
#include <QTimer>
#include <QWidget>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
class Motion final : public QWidget {
    unsigned frame = 0;
    QImage noise;
    QElapsedTimer statusClock;
    quint64 paints = 0, lastPaints = 0;
    qint64 lastStatusMs = 0;
    int requestedFps = 0, timerIntervalMs = 0;
    QString statusPath, viewerPidFile;
#ifdef Q_OS_WIN
    struct Overlap {
        HWND source;
        DWORD viewerPid;
        QRect sourceRect;
        QRegion covered;
        bool sourceFound = false;
    };
    static BOOL CALLBACK observeViewer(HWND window, LPARAM param) {
        auto &overlap = *reinterpret_cast<Overlap *>(param);
        if (window == overlap.source) { overlap.sourceFound = true; return FALSE; }
        DWORD pid = 0;
        GetWindowThreadProcessId(window, &pid);
        if (pid == overlap.viewerPid && IsWindowVisible(window) && !IsIconic(window)) {
            RECT rect;
            if (GetWindowRect(window, &rect)) {
                overlap.covered += QRect(rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top)
                                      .intersected(overlap.sourceRect);
            }
        }
        return TRUE;
    }
#endif
    void status() {
        const qint64 at = statusClock.elapsed();
        const double paintFps = at > lastStatusMs ? (paints - lastPaints) * 1000. / (at - lastStatusMs) : 0;
        QJsonObject row {{"status_version", 1}, {"elapsed_ms", double(at)}, {"paint_count", double(paints)},
                         {"paint_fps", paintFps}, {"requested_fps", requestedFps}, {"timer_interval_ms", timerIntervalMs},
                         {"qt_visible", isVisible()}, {"qt_minimized", isMinimized()}};
#ifdef Q_OS_WIN
        const HWND own = reinterpret_cast<HWND>(winId());
        row["native_visible"] = bool(IsWindowVisible(own)); row["native_minimized"] = bool(IsIconic(own));
        RECT rect {}; POINT origin {};
        if (GetClientRect(own, &rect) && ClientToScreen(own, &origin)) {
            const QRect source(origin.x, origin.y, rect.right - rect.left, rect.bottom - rect.top);
            row["client_geometry"] = QJsonObject {{"x", source.x()}, {"y", source.y()},
                                                 {"width", source.width()}, {"height", source.height()}};
            QFile file(viewerPidFile);
            bool validPid = false;
            const DWORD pid = !viewerPidFile.isEmpty() && file.open(QIODevice::ReadOnly) ? file.read(32).trimmed().toUInt(&validPid) : 0;
            row["viewer_pid_available"] = validPid && pid != 0;
            if (validPid && pid && source.width() > 0 && source.height() > 0) {
                Overlap overlap {own, pid, source, {}, false};
                EnumWindows(observeViewer, reinterpret_cast<LPARAM>(&overlap));
                qint64 covered = 0;
                for (const QRect &part : overlap.covered) covered += qint64(part.width()) * part.height();
                row["source_found_in_z_order"] = overlap.sourceFound;
                row["viewer_overlap_fraction"] = double(covered) / (double(source.width()) * source.height());
            }
        }
#endif
        // Owned source metadata only: no screenshots, other window titles or input/focus changes.
        const QByteArray bytes = QJsonDocument(row).toJson(QJsonDocument::Compact);
        QSaveFile latest(statusPath);
        if (latest.open(QIODevice::WriteOnly)) { latest.write(bytes + '\n'); latest.commit(); }
        QFile history(statusPath + ".jsonl");
        if (history.open(QIODevice::WriteOnly | QIODevice::Append)) history.write(bytes + '\n');
        lastStatusMs = at; lastPaints = paints;
    }
public:
    Motion(int fps, int width, int height, bool withNoise, const QString &statusFile = {}, const QString &viewerFile = {}) {
        setWindowTitle("Beam loopback test pattern");
        setWindowFlag(Qt::WindowStaysOnTopHint);
        setAttribute(Qt::WA_OpaquePaintEvent);
        setGeometry(20, 180, width, height);
        if (withNoise) {
            noise = QImage(width * 2, height * 2, QImage::Format_RGB32);
            QRandomGenerator random(1234);
            auto* pixels = reinterpret_cast<quint32*>(noise.bits());
            for (qsizetype i = 0; i < qsizetype(noise.width()) * noise.height(); ++i) pixels[i] = random.generate() | 0xff000000u;
        }
        auto* timer = new QTimer(this);
        timer->setTimerType(Qt::PreciseTimer);
        connect(timer, &QTimer::timeout, this, [this] { ++frame; update(); });
        requestedFps = fps; timerIntervalMs = qMax(1, 1000 / qMax(1, fps));
        timer->start(timerIntervalMs);
        if (!statusFile.isEmpty()) {
            statusPath = statusFile; viewerPidFile = viewerFile; statusClock.start();
            auto *heartbeat = new QTimer(this);
            connect(heartbeat, &QTimer::timeout, this, [this] { status(); });
            heartbeat->start(5000);
        }
    }
    void paintEvent(QPaintEvent*) override {
        ++paints;
        QPainter painter(this);
        if (!noise.isNull()) {
            const int dx = int((frame * 7) % unsigned(width())), dy = int((frame * 5) % unsigned(height()));
            painter.drawImage(QPoint(0, 0), noise, QRect(dx, dy, width(), height()));
            return;
        }
        for (int y = 0; y < height(); y += 24) for (int x = 0; x < width(); x += 24) {
            const unsigned value = (unsigned(x * 1103515245u) ^ unsigned(y * 2654435761u)) + frame * 134775813u;
            painter.fillRect(x, y, 24, 24, QColor((value >> 16) & 255, (value >> 8) & 255, value & 255));
        }
    }
};
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    int fps = 60, width = 960, height = 540;
    bool withNoise = false;
    QString statusPath, viewerPidFile;
    const QStringList args = app.arguments();
    for (int i = 1; i < args.size(); ++i) {
        if (args[i] == "--fps" && i + 1 < args.size()) fps = args[++i].toInt();
        else if (args[i] == "--size" && i + 1 < args.size()) {
            const auto parts = args[++i].split('x');
            if (parts.size() == 2) { width = parts[0].toInt(); height = parts[1].toInt(); }
        } else if (args[i] == "--noise") withNoise = true;
        else if (args[i] == "--status" && i + 1 < args.size()) statusPath = args[++i];
        else if (args[i] == "--viewer-pid-file" && i + 1 < args.size()) viewerPidFile = args[++i];
    }
    Motion motion(fps, qBound(64, width, 3840), qBound(64, height, 2160), withNoise, statusPath, viewerPidFile);
    motion.show();
    return app.exec();
}
