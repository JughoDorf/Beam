// Deterministic moving content for owned loopback network tests. No input,
// capture, display changes, screenshots or connections are performed here.
#include <QApplication>
#include <QWidget>
#include <QPainter>
#include <QTimer>
class Motion final : public QWidget {
    unsigned frame = 0;
public:
    Motion() {
        setWindowTitle("Beam loopback test pattern");
        setWindowFlag(Qt::WindowStaysOnTopHint);
        setAttribute(Qt::WA_OpaquePaintEvent);
        setGeometry(20, 180, 960, 540);
        auto* timer = new QTimer(this);
        connect(timer, &QTimer::timeout, this, [this] { ++frame; update(); });
        timer->start(16);
    }
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        for (int y = 0; y < height(); y += 24) for (int x = 0; x < width(); x += 24) {
            const unsigned value = (unsigned(x * 1103515245u) ^ unsigned(y * 2654435761u)) + frame * 134775813u;
            painter.fillRect(x, y, 24, 24, QColor((value >> 16) & 255, (value >> 8) & 255, value & 255));
        }
    }
};
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    Motion motion; motion.show();
    return app.exec();
}
