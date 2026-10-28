// Deterministic moving content for owned loopback network tests. No input,
// capture, display changes, screenshots or connections are performed here.
//
//   beam-network-motion.exe                       960x540 colour blocks at ~60 Hz (default)
//   beam-network-motion.exe --fps 165 --size 1600x900 --noise
//
// --noise scrolls a pre-generated full-entropy image every frame: the encoder sees new detail
// over the whole window (worst case for bitrate), while painting costs only one blit.
#include <QApplication>
#include <QImage>
#include <QPainter>
#include <QRandomGenerator>
#include <QTimer>
#include <QWidget>
class Motion final : public QWidget {
    unsigned frame = 0;
    QImage noise;
public:
    Motion(int fps, int width, int height, bool withNoise) {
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
        timer->start(qMax(1, 1000 / qMax(1, fps)));
    }
    void paintEvent(QPaintEvent*) override {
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
    const QStringList args = app.arguments();
    for (int i = 1; i < args.size(); ++i) {
        if (args[i] == "--fps" && i + 1 < args.size()) fps = args[++i].toInt();
        else if (args[i] == "--size" && i + 1 < args.size()) {
            const auto parts = args[++i].split('x');
            if (parts.size() == 2) { width = parts[0].toInt(); height = parts[1].toInt(); }
        } else if (args[i] == "--noise") withNoise = true;
    }
    Motion motion(fps, qBound(64, width, 3840), qBound(64, height, 2160), withNoise);
    motion.show();
    return app.exec();
}
