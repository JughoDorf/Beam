#pragma once
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QUrl>
#include <QVersionNumber>

struct BeamUpdateRelease {
    QString version, name;
    QUrl url;
    QByteArray sha256;
    qint64 bytes = 0;
    bool combined = false;
};

inline BeamUpdateRelease beamFindClientUpdate(const QByteArray& feed, const QString& current, bool preview,
                                              const QString& installedServer = {}) {
    BeamUpdateRelease result;
    if (feed.size() > 512 * 1024) return result;
    const auto document = QJsonDocument::fromJson(feed);
    if (!document.isObject()) return result;
    const auto root = document.object();
    const QRegularExpression versionPattern(QStringLiteral("^(0|[1-9][0-9]{0,5})\\.(0|[1-9][0-9]{0,5})\\.(0|[1-9][0-9]{0,5})$"));
    const bool combined = !installedServer.isEmpty();
    if (!versionPattern.match(current).hasMatch() ||
        (combined && !versionPattern.match(installedServer).hasMatch())) return result;
    const auto clientVersion = QVersionNumber::fromString(current);
    const auto serverVersion = QVersionNumber::fromString(installedServer);
    const QRegularExpression namePattern(combined
        ? QStringLiteral("^BeamSetup-([0-9]+\\.[0-9]+\\.[0-9]+)\\.exe$")
        : QStringLiteral("^BeamClientSetup-([0-9]+\\.[0-9]+\\.[0-9]+)\\.exe$"));
    const QRegularExpression tagPattern(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._-]{0,95}$"));
    const QRegularExpression hashPattern(QStringLiteral("^[a-f0-9]{64}$"));
    const auto consider = [&](const QJsonArray& files, const QJsonObject& release) {
        for (const auto& value : files) {
            const auto file = value.toObject();
            const auto name = file.value("name").toString();
            const auto match = namePattern.match(name);
            if (!match.hasMatch()) continue;
            const auto version = match.captured(1);
            const auto tag = file.value("tag").toString();
            const auto hash = file.value("sha256").toString();
            const double size = file.value("bytes").toDouble(-1);
            const auto expected = QStringLiteral("https://github.com/JughoDorf/beam-site/releases/download/") + tag + '/' + name;
            const auto target = QVersionNumber::fromString(version);
            if (combined && (release.value("client_version").toString() != version ||
                release.value("server_version").toString() != version || release.value("tag").toString() != tag ||
                target < serverVersion || target < clientVersion || (target == serverVersion && target == clientVersion))) continue;
            if (!combined && target <= clientVersion) continue;
            if (!versionPattern.match(version).hasMatch() || !tagPattern.match(tag).hasMatch() ||
                !hashPattern.match(hash).hasMatch() || size < 1 || size > 256 * 1024 * 1024 || size != qint64(size) ||
                file.value("url").toString() != expected) continue;
            if (result.version.isEmpty() || target > QVersionNumber::fromString(result.version))
                result = {version, name, QUrl(expected), hash.toLatin1(), qint64(size), combined};
        }
    };
    consider(root.value("files").toArray(), root.value("stable").toObject());
    const auto channel = root.value("preview").toObject();
    if (preview && channel.value("status").toString() == "prerelease") consider(channel.value("files").toArray(), channel);
    return result;
}
