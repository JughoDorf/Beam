#include "backend/nvhttp.h"
#include <QCoreApplication>
#include <QTcpServer>
#include <QTcpSocket>
#include <QElapsedTimer>
#include <QThread>
#include <QTest>
#include <atomic>
#include <functional>
#include <cstdio>
#include <cstdlib>

// HTTP-only fixtures: no real client certificate, credentials or installed settings.
IdentityManager::IdentityManager() {}
IdentityManager* IdentityManager::get() { static IdentityManager identity; return &identity; }
QString IdentityManager::getUniqueId() { return "isolated-test"; }
QSslConfiguration IdentityManager::getSslConfig() { return QSslConfiguration::defaultConfiguration(); }
extern "C" const char* LiGetLaunchUrlQueryParameters() { return ""; }

static void require(bool ok, const char* reason) { if (!ok) { std::fprintf(stderr, "FAIL: %s\n", reason); std::exit(1); } }
static void waitFor(const std::function<bool()>& done) {
    QElapsedTimer timer; timer.start(); while (!done() && timer.elapsed() < 3000) QTest::qWait(1);
    require(done(), "operation completes within test deadline");
}
class Request : public QThread {
public:
    quint16 port; bool cancelable; bool success = false, cancelled = false;
    Request(quint16 p, bool c) : port(p), cancelable(c) {}
    void run() override {
        try {
            NvHTTP http(NvAddress("127.0.0.1", port), 0, QSslCertificate(), false);
            http.setCancelableRequests(cancelable);
            auto response = http.openConnectionToString(QUrl("http://127.0.0.1:" + QString::number(port)), "switch-fixture", {}, 5000, NvHTTP::NVLL_NONE);
            success = response == "ok";
        } catch (const QtNetworkReplyException&) { cancelled = true; }
    }
};
int main(int argc, char** argv) {
    QCoreApplication app(argc, argv); QTcpServer server;
    require(server.listen(QHostAddress::LocalHost, 0), "own loopback server");
    QTcpSocket* socket = nullptr; bool seen = false;
    QObject::connect(&server, &QTcpServer::newConnection, [&] {
        socket = server.nextPendingConnection();
        QObject::connect(socket, &QTcpSocket::readyRead, socket, [&] { socket->readAll(); seen = true; });
        QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
    });
    Request cancellable(server.serverPort(), true); cancellable.start(); waitFor([&] { return seen; });
    QElapsedTimer timer; timer.start(); cancellable.requestInterruption();
    require(cancellable.wait(500), "closing does not wait the five-second network timeout");
    require(cancellable.cancelled && !cancellable.success, "interrupted request fails rather than reporting a successful switch");
    std::printf("PASS interrupted HTTP request exits in %lld ms\n", (long long)timer.elapsed());
    QTest::qWait(30); seen = false;
    Request unchanged(server.serverPort(), false); unchanged.start(); waitFor([&] { return seen; });
    unchanged.requestInterruption(); require(!unchanged.wait(80), "ordinary HTTP request is unaffected by opt-in cancellation");
    socket->write("HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: 2\r\n\r\nok"); socket->disconnectFromHost();
    waitFor([&] { return unchanged.isFinished(); }); unchanged.wait();
    require(unchanged.success && !unchanged.cancelled, "ordinary request completes normally");
    std::puts("PASS opt-in cancellation preserves standard NvHTTP behavior");
}
