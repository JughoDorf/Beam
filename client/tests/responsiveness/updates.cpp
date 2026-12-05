#include "backend/autoupdatechecker.h"
#include "beamversion.h"
#include "path.h"
#include <QDir>
#include <QCoreApplication>
#include <QStandardPaths>
#include <QSettings>
#include <QTemporaryDir>
#include <QFile>
#include <QTimer>
#include <QTest>
#include <deque>
#include <cstdio>
#include <cstdlib>
#include <cstring>

static void require(bool ok, const char* reason) { if (!ok) { std::fprintf(stderr, "FAIL: %s\n", reason); std::exit(1); } }
static void waitFor(const std::function<bool()>& done) {
    QElapsedTimer timer; timer.start();
    while (!done() && timer.elapsed() < 3000) QTest::qWait(1);
    require(done(), "async operation completes");
}
struct Response { QByteArray body; int status = 200; QUrl redirect; bool delayed = false; bool onlyOnFinished = false; };
class Reply : public QNetworkReply {
public:
    Reply(const QNetworkRequest& request, const Response& response, QObject* parent) : QNetworkReply(parent), body(response.body) {
        setRequest(request); setUrl(request.url()); setOperation(QNetworkAccessManager::GetOperation);
        setAttribute(QNetworkRequest::HttpStatusCodeAttribute, response.status);
        if (!response.redirect.isEmpty()) setAttribute(QNetworkRequest::RedirectionTargetAttribute, response.redirect);
        open(QIODevice::ReadOnly);
        if (!response.delayed) QTimer::singleShot(0, this, [this, response] {
            if (isFinished()) return;
            if (!response.onlyOnFinished) emit readyRead();
            if (isFinished()) return;
            setFinished(true); emit finished();
        });
    }
    void abort() override { if (isFinished()) return; setError(OperationCanceledError, "Cancelled"); setFinished(true); emit finished(); }
    qint64 bytesAvailable() const override { return body.size() - offset + QNetworkReply::bytesAvailable(); }
protected:
    qint64 readData(char* output, qint64 length) override {
        auto count = qMin(length, qint64(body.size()) - offset); if (!count) return -1;
        std::memcpy(output, body.constData() + offset, size_t(count)); offset += count; return count;
    }
private:
    QByteArray body; qint64 offset = 0;
};
class Network : public QNetworkAccessManager {
public:
    std::deque<Response>* responses; QList<QUrl>* requests;
    Network(QObject* parent, std::deque<Response>* r, QList<QUrl>* q) : QNetworkAccessManager(parent), responses(r), requests(q) {}
protected:
    QNetworkReply* createRequest(Operation op, const QNetworkRequest& request, QIODevice*) override {
        require(op == GetOperation && !responses->empty(), "expected bounded GET request");
        requests->append(request.url()); auto response = responses->front(); responses->pop_front();
        return new Reply(request, response, this);
    }
};
class Checker : public AutoUpdateChecker {
public:
    std::deque<Response> responses; QList<QUrl> requests;
    QString serverVersion, launched;
protected:
    QNetworkAccessManager* createNetworkManager() override { return new Network(this, &responses, &requests); }
    QString installedServerVersion() const override { return serverVersion; }
    bool launchInstaller(const QString& path) override { launched = path; return true; }
};
static QJsonObject release(QString version, QByteArray payload) {
    const auto name = "BeamClientSetup-" + version + ".exe";
    return {{"name", name}, {"tag", "test-release"}, {"bytes", payload.size()},
            {"sha256", QString::fromLatin1(QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex())},
            {"url", "https://github.com/JughoDorf/beam-site/releases/download/test-release/" + name}};
}
static QByteArray feed(QJsonObject file) { return QJsonDocument(QJsonObject{{"files", QJsonArray{file}}}).toJson(); }
int main(int argc, char** argv) {
    QCoreApplication app(argc, argv); QTemporaryDir settings; require(settings.isValid(), "isolated preferences");
    QCoreApplication::setOrganizationName("BeamResponseTests"); QCoreApplication::setApplicationName("Updates");
    QStandardPaths::setTestModeEnabled(true);
    const auto previousDirectory = QDir::currentPath();
    require(QDir::setCurrent(settings.path()), "portable cache belongs to test directory");
    Path::initialize(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    for (auto scope : {QSettings::UserScope, QSettings::SystemScope}) QSettings::setPath(QSettings::IniFormat, scope, settings.path());
    const QByteArray payload("test installer payload, never executed");
    auto stable = release("2.0.12", payload), preview = release("2.1.0", payload);
    auto root = QJsonObject{{"files", QJsonArray{stable}}, {"preview", QJsonObject{{"status", "prerelease"}, {"files", QJsonArray{preview}}}}};
    auto json = QJsonDocument(root).toJson();
    require(beamFindClientUpdate(json, "2.0.11", false).version == "2.0.12", "stable channel is default");
    require(beamFindClientUpdate(json, "2.0.11", true).version == "2.1.0", "preview is explicit opt-in");
    require(beamFindClientUpdate(json, "2.1.0", true).version.isEmpty(), "no equal version or downgrade");
    require(beamFindClientUpdate(feed(release("2.0.10", payload)), "2.0.9", false).version == "2.0.10", "numeric version ordering");
    require(beamFindClientUpdate(QByteArray(513 * 1024, 'x'), "2.0.11", true).version.isEmpty(), "feed size bound");
    require(beamFindClientUpdate("broken", "2.0.11", true).version.isEmpty(), "bad JSON rejected");
    for (auto field : {"url", "sha256", "name", "tag", "bytes"}) {
        auto bad = stable; bad.remove(field); require(beamFindClientUpdate(feed(bad), "2.0.11", false).version.isEmpty(), "mandatory metadata");
    }
    for (auto url : {"http://github.com/JughoDorf/beam-site/releases/download/test-release/BeamClientSetup-2.0.12.exe", "https://evil.example/BeamClientSetup-2.0.12.exe"}) {
        auto bad = stable; bad["url"] = url; require(beamFindClientUpdate(feed(bad), "2.0.11", false).version.isEmpty(), "arbitrary or insecure URL rejected");
    }
    for (auto size : {-1.0, 0.0, 1.5, double(257 * 1024 * 1024)}) {
        auto bad = stable; bad["bytes"] = size; require(beamFindClientUpdate(feed(bad), "2.0.11", false).version.isEmpty(), "invalid download size rejected");
    }
    require(beamFindClientUpdate(feed(release("02.1.0", payload)), "2.0.11", false).version.isEmpty(), "noncanonical version rejected");
    auto server = stable; server["name"] = "BeamServerSetup-2.0.12.exe";
    require(beamFindClientUpdate(feed(server), "2.0.11", true).version.isEmpty(), "server installer is not a client update");
    auto combined = release("2.0.12", payload);
    combined["name"] = "BeamSetup-2.0.12.exe";
    combined["url"] = "https://github.com/JughoDorf/beam-site/releases/download/test-release/BeamSetup-2.0.12.exe";
    auto windows = QJsonObject{{"tag", "test-release"}, {"client_version", "2.0.12"}, {"server_version", "2.0.12"}};
    auto fullFeed = [&] { return QJsonDocument(QJsonObject{{"files", QJsonArray{stable, combined}}, {"stable", windows}}).toJson(); };
    require(beamFindClientUpdate(fullFeed(), "2.0.11", false, "2.0.11").combined, "installed pair uses one verified bundle");
    require(beamFindClientUpdate(fullFeed(), "2.0.12", false, "2.0.11").combined, "pair may catch up one older component");
    require(beamFindClientUpdate(fullFeed(), "2.0.11", false, "2.0.13").version.isEmpty(), "server downgrade rejected");
    windows["server_version"] = "2.0.10";
    require(beamFindClientUpdate(fullFeed(), "2.0.11", false, "2.0.11").version.isEmpty(), "mixed bundle rejected");
    stable = release("9.8.7", payload); // Always newer than this locally built client.
    Checker updates;
    require(updates.automatic() && !updates.includePreview() && !updates.busy(), "defaults and construction issue no requests");
    auto offer = [&] {
        updates.responses.push_back({feed(stable)}); updates.checkNow(); waitFor([&] { return !updates.busy(); });
        require(updates.available() && updates.newVersion() == "9.8.7", "actual checker uses validated Beam feed");
    };
    offer();
    require(updates.requests.first() == QUrl("https://jughodorf.github.io/beam-site/downloads.json"), "official update feed");
    updates.responses.push_back({{}, 302, QUrl("https://release-assets.githubusercontent.com/test")});
    updates.responses.push_back({payload, 200, {}, false, true}); // unread final bytes are consumed
    updates.download(); waitFor([&] { return !updates.busy(); }); require(updates.ready(), "redirect and verified complete download");
    const auto path = Path::getCacheFileInfo("updates/9.8.7/" + stable["name"].toString()).absoluteFilePath();
    QFile file(path); require(file.open(QIODevice::ReadOnly) && file.readAll() == payload, "saved payload is exact"); file.close();
    require(file.open(QIODevice::Append), "tamper fixture opens"); file.write("tamper"); file.close();
    updates.showInstaller(); require(!updates.ready(), "tampered installer cannot be offered"); file.remove();
    for (auto bad : {payload.left(3), QByteArray(payload.size(), 'x'), payload + "overflow"}) {
        offer(); updates.responses.push_back({bad}); updates.download(); waitFor([&] { return !updates.busy(); });
        require(!updates.ready() && !QFile::exists(path), "partial, bad digest or oversized download rejected atomically");
    }
    offer(); updates.responses.push_back({{}, 302, QUrl("http://evil.example/installer")});
    updates.download(); waitFor([&] { return !updates.busy(); }); require(!updates.ready(), "untrusted redirect rejected before request");
    offer(); for (int i = 0; i < 5; ++i) updates.responses.push_back({{}, 302, QUrl("https://github.com/again")});
    updates.download(); waitFor([&] { return !updates.busy(); }); require(!updates.ready() && updates.responses.empty(), "redirect loop is bounded");
    offer(); updates.responses.push_back({payload, 200, {}, true}); updates.download(); require(updates.busy(), "download active");
    updates.setSessionActive(true); require(!updates.busy() && !updates.ready() && !QFile::exists(path), "session start aborts transfer and removes partial file");
    auto count = updates.requests.size(); updates.checkNow(); updates.download(); updates.start();
    require(updates.requests.size() == count, "no update traffic while streaming");
    updates.setSessionActive(false);
    updates.responses.push_back({"", 503}); updates.checkNow(); waitFor([&] { return !updates.busy(); }); require(!updates.available(), "server error is not an update");
    QSettings().remove("beamupdates/checked"); Checker background;
    background.responses.push_back({"", 503}); background.start(); waitFor([&] { return !background.busy(); });
    count = background.requests.size(); require(count == 1, "automatic check starts without a manual action");
    background.start(); require(background.requests.size() == count, "background failures do not retry on every navigation");
    updates.setAutomatic(false); require(!updates.automatic(), "automatic checking can be disabled");
    Checker pair;
    require(!pair.automaticInstall(), "installer launch is opt-in");
    pair.serverVersion = BEAM_VERSION_STR;
    pair.setAutomaticInstall(true);
    auto newBundle = release("9.8.7", payload);
    newBundle["name"] = "BeamSetup-9.8.7.exe";
    newBundle["url"] = "https://github.com/JughoDorf/beam-site/releases/download/test-release/BeamSetup-9.8.7.exe";
    const auto combinedFeed = QJsonDocument(QJsonObject{
        {"files", QJsonArray{newBundle}},
        {"stable", QJsonObject{{"tag", "test-release"}, {"client_version", "9.8.7"}, {"server_version", "9.8.7"}}}
    }).toJson();
    pair.responses.push_back({combinedFeed});
    pair.responses.push_back({payload});
    pair.checkNow();
    waitFor([&] { return !pair.busy(); });
    require(pair.requests.size() == 2 && pair.launched.endsWith("/BeamSetup-9.8.7.exe") && !pair.ready(),
            "full package is downloaded, verified, and handed to the Windows installer");
    QFile verified(pair.launched);
    require(verified.open(QIODevice::ReadOnly) && verified.readAll() == payload, "launch hook only sees complete verified payload");
    verified.close();
    require(QDir::setCurrent(previousDirectory), "restore working directory before test cleanup");
    std::puts("PASS update channels, metadata, redirects, verified atomic downloads, cancellation, stream pause and retry bounds");
}
