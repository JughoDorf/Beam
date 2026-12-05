#include "autoupdatechecker.h"
#include "../beamversion.h"
#include "../path.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
#include <functional>
#ifdef Q_OS_WIN32
#include <qt_windows.h>
#include <shellapi.h>
#endif

AutoUpdateChecker::AutoUpdateChecker(QObject* parent) : QObject(parent) {}
AutoUpdateChecker::~AutoUpdateChecker() { clearTransfer(); }
QNetworkAccessManager* AutoUpdateChecker::createNetworkManager() { return new QNetworkAccessManager(this); }
QString AutoUpdateChecker::installedServerVersion() const {
#ifdef Q_OS_WIN32
    QSettings entry(QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\BeamServer"),
                    QSettings::Registry64Format);
    const auto location = entry.value("InstallLocation").toString();
    if (!location.isEmpty() && QFileInfo(QDir(location).filePath("beam-server.exe")).isFile())
        return entry.value("DisplayVersion", "unknown").toString();
#endif
    return {};
}
bool AutoUpdateChecker::supported() const {
#ifdef Q_OS_WIN32
    return true;
#else
    return false;
#endif
}
bool AutoUpdateChecker::automatic() const { return QSettings().value("beamupdates/automatic", true).toBool(); }
bool AutoUpdateChecker::includePreview() const { return QSettings().value("beamupdates/preview", false).toBool(); }
bool AutoUpdateChecker::automaticInstall() const { return QSettings().value("beamupdates/automaticInstall", false).toBool(); }
void AutoUpdateChecker::message(const QString& text) { m_Status = text; emit stateChanged(); }
void AutoUpdateChecker::setAutomatic(bool value) { QSettings().setValue("beamupdates/automatic", value); emit stateChanged(); }
void AutoUpdateChecker::setAutomaticInstall(bool value) {
    QSettings().setValue("beamupdates/automaticInstall", value);
    emit stateChanged();
}
void AutoUpdateChecker::setIncludePreview(bool value) {
    if (busy()) return;
    QSettings().setValue("beamupdates/preview", value);
    m_Release = {}; m_DownloadPath.clear(); m_Status.clear(); emit stateChanged();
}
void AutoUpdateChecker::setSessionActive(bool active) { m_SessionActive = active; if (active) cancel(); }
void AutoUpdateChecker::start() {
#ifdef Q_OS_WIN32
    const auto elapsed = QDateTime::currentSecsSinceEpoch() - QSettings().value("beamupdates/checked", 0).toLongLong();
    if (automatic() && (!m_LastAttempt.isValid() || m_LastAttempt.elapsed() >= 60 * 60 * 1000) &&
        (elapsed < 0 || elapsed >= 24 * 60 * 60)) check(false);
#endif
}
void AutoUpdateChecker::checkNow() { check(true); }
void AutoUpdateChecker::clearTransfer() {
    if (m_Reply) { m_Reply->disconnect(this); m_Reply->abort(); m_Reply->deleteLater(); m_Reply = nullptr; }
    m_File.reset();
    if (m_Nam) { m_Nam->deleteLater(); m_Nam = nullptr; }
}
void AutoUpdateChecker::cancel() {
    if (!busy()) return;
    clearTransfer();
    message(m_SessionActive ? tr("Обновления остановлены на время сеанса") : tr("Загрузка отменена"));
}
void AutoUpdateChecker::check(bool manual) {
    if (!supported() || busy() || m_SessionActive) return;
    m_LastAttempt.start();
    m_Feed.clear(); m_Release = {}; m_DownloadPath.clear(); m_Received = 0;
    m_Nam = createNetworkManager();
    QNetworkRequest request(QUrl(QStringLiteral("https://jughodorf.github.io/beam-site/downloads.json")));
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    request.setTransferTimeout(10000);
    m_Reply = m_Nam->get(request); m_Reply->setReadBufferSize(64 * 1024);
    message(manual ? tr("Проверяем обновления Beam…") : QString());
    connect(m_Reply, &QIODevice::readyRead, this, [this] { m_Feed += m_Reply->readAll(); if (m_Feed.size() > 512 * 1024) m_Reply->abort(); });
    QTimer::singleShot(15000, m_Reply, [reply=m_Reply] { if (!reply->isFinished()) reply->abort(); });
    connect(m_Reply, &QNetworkReply::finished, this, [this, manual] {
        m_Feed += m_Reply->readAll();
        const bool success = m_Reply->error() == QNetworkReply::NoError && m_Reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200 &&
                             m_Feed.size() <= 512 * 1024 && QJsonDocument::fromJson(m_Feed).isObject();
        clearTransfer();
        if (!success) { m_Feed.clear(); message(manual ? tr("Не удалось проверить обновления. Попробуйте позже.") : QString()); return; }
        m_Release = beamFindClientUpdate(m_Feed, BEAM_VERSION_STR, includePreview(), installedServerVersion());
        QSettings().setValue("beamupdates/checked", QDateTime::currentSecsSinceEpoch()); m_Feed.clear();
        message(available() ? (m_Release.combined ? tr("Доступно обновление сервера и клиента Beam %1")
                                                 : tr("Доступен Beam Client %1")).arg(newVersion())
                            : manual ? tr("Подходящих обновлений в выбранном канале нет") : QString());
        if (m_Release.combined && automaticInstall()) download();
    });
}
void AutoUpdateChecker::download() {
    if (busy() || m_SessionActive || !available() || ready()) return;
    const auto cache = Path::getCacheFileInfo("updates").absoluteFilePath();
    const auto directory = cache + '/' + newVersion();
    if (cache.isEmpty() || !QDir().mkpath(directory)) { message(tr("Не удалось создать папку обновления")); return; }
    m_File = std::make_unique<QSaveFile>(directory + '/' + m_Release.name); m_File->setDirectWriteFallback(false);
    if (!m_File->open(QIODevice::WriteOnly)) { m_File.reset(); message(tr("Не удалось сохранить обновление")); return; }
    m_Hash.reset(); m_Received = 0; m_ProgressTimer.start(); m_Nam = createNetworkManager();
    m_Nam->setRedirectPolicy(QNetworkRequest::ManualRedirectPolicy);
    auto redirects = std::make_shared<int>(0);
    auto issue = std::make_shared<std::function<void(QUrl)>>();
    std::weak_ptr<std::function<void(QUrl)>> weakIssue = issue;
    *issue = [this, redirects, weakIssue](QUrl url) {
        const auto host = url.host();
        if (url.scheme() != "https" || (url.port() != -1 && url.port() != 443) || !url.userInfo().isEmpty() ||
            (host != "github.com" && host != "release-assets.githubusercontent.com" && host != "objects.githubusercontent.com")) {
            clearTransfer(); message(tr("Недопустимый адрес загрузки обновления")); return;
        }
        QNetworkRequest request(url); request.setTransferTimeout(20000);
        m_Reply = m_Nam->get(request); m_Reply->setReadBufferSize(64 * 1024);
        auto keepIssue = weakIssue.lock();
        const auto consume = [this] {
            const auto code = m_Reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto chunk = m_Reply->readAll(); if (code != 200) return true;
            m_Received += chunk.size();
            if (m_Received > m_Release.bytes || m_File->write(chunk) != chunk.size()) return false;
            m_Hash.addData(chunk);
            if (m_ProgressTimer.elapsed() >= 100) { m_ProgressTimer.restart(); emit stateChanged(); }
            return true;
        };
        connect(m_Reply, &QIODevice::readyRead, this, [this, consume] { if (!consume()) m_Reply->abort(); });
        connect(m_Reply, &QNetworkReply::finished, this, [this, redirects, keepIssue, consume] {
            const bool dataOk = consume();
            const auto code = m_Reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto redirect = m_Reply->attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl();
            const auto next = m_Reply->url().resolved(redirect); const bool networkOk = m_Reply->error() == QNetworkReply::NoError;
            m_Reply->deleteLater(); m_Reply = nullptr;
            if (networkOk && code >= 300 && code < 400 && !redirect.isEmpty() && ++*redirects <= 4) { (*keepIssue)(next); return; }
            if (!dataOk || !networkOk || code != 200 || m_Received != m_Release.bytes || m_Hash.result().toHex() != m_Release.sha256) {
                clearTransfer(); message(tr("Обновление не прошло проверку размера или SHA-256. Загрузка отменена.")); return;
            }
            const QString path = m_File->fileName();
            if (!m_File->commit()) { clearTransfer(); message(tr("Не удалось сохранить обновление")); return; }
            clearTransfer(); m_DownloadPath = path;
            message(tr("Обновление скачано и проверено."));
            if (m_Release.combined && automaticInstall()) installDownloaded();
        });
    };
    (*issue)(m_Release.url);
    if (busy()) {
        QTimer::singleShot(10 * 60 * 1000, m_Nam, [this] { if (busy()) cancel(); });
        message((m_Release.combined ? tr("Скачиваем комплект Beam %1…") : tr("Скачиваем Beam Client %1…")).arg(newVersion()));
    }
}
bool AutoUpdateChecker::verifyDownloaded() {
    if (m_SessionActive || busy() || !ready()) return false;
    QFile file(m_DownloadPath); QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!file.open(QIODevice::ReadOnly) || file.size() != m_Release.bytes || !hash.addData(&file) || hash.result().toHex() != m_Release.sha256) {
        m_DownloadPath.clear(); message(tr("Скачанный файл изменился. Загрузите обновление повторно.")); return false;
    }
    return true;
}
void AutoUpdateChecker::showInstaller() {
    if (verifyDownloaded()) QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(m_DownloadPath).absolutePath()));
}
bool AutoUpdateChecker::launchInstaller(const QString& path) {
#ifdef Q_OS_WIN32
    const auto native = QDir::toNativeSeparators(path);
    const auto result = ShellExecuteW(nullptr, L"open", reinterpret_cast<const wchar_t*>(native.utf16()),
                                      nullptr, nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(result) > 32;
#else
    Q_UNUSED(path)
    return false;
#endif
}
void AutoUpdateChecker::installDownloaded() {
    if (!verifyDownloaded()) return;
    if (!launchInstaller(m_DownloadPath)) {
        message(tr("Windows не запустила установщик. Повторите запуск из настроек обновления."));
        return;
    }
    m_DownloadPath.clear();
    message(tr("Установщик запущен. Beam закрывается для обновления."));
    QCoreApplication::quit();
}
