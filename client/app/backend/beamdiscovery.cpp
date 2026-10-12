#include "beamdiscovery.h"
#include <QNetworkInterface>
#include <QNetworkProxy>
#include <QRegularExpression>
#include <QXmlStreamReader>
#include <QTimer>

BeamDiscovery::BeamDiscovery(QObject* parent) : QObject(parent), m_Network(this)
{
    m_Network.setProxy(QNetworkProxy::NoProxy);
}

QStringList BeamDiscovery::expandTargets(const QString& targets, QString& error)
{
    error.clear();
    QSet<QString> seen;
    QStringList result;
    const auto tokens = targets.split(QRegularExpression("[\\s,;]+"), Qt::SkipEmptyParts);
    for (const auto& token : tokens) {
        QStringList addresses;
        if (token.contains('/')) {
            const auto subnet = QHostAddress::parseSubnet(token);
            if (subnet.first.protocol() != QAbstractSocket::IPv4Protocol || subnet.second < 22 || subnet.second > 32) {
                error = tr("Укажите IPv4-подсеть /22…/32. Для больших VPN используйте адреса нужных ПК, а не всю сеть.");
                return {};
            }
            const int bits = 32 - subnet.second;
            const quint32 count = quint32(1) << bits;
            const quint32 base = subnet.first.toIPv4Address() & ~(count - 1);
            const quint32 first = subnet.second <= 30 ? 1 : 0;
            const quint32 last = subnet.second <= 30 ? count - 1 : count;
            for (quint32 i = first; i < last; i++) addresses.append(QHostAddress(base + i).toString());
        }
        else {
            const QHostAddress address(token);
            if (address.isNull() || address.isMulticast() || address == QHostAddress::AnyIPv4 || address == QHostAddress::AnyIPv6 || address == QHostAddress::Broadcast) {
                error = tr("Введите IP-адреса через запятую или IPv4-подсеть, например 192.168.1.0/24.");
                return {};
            }
            addresses.append(address.toString());
        }
        for (const auto& address : addresses) {
            if (!seen.contains(address)) {
                seen.insert(address); result.append(address);
                if (result.size() > 1024) {
                    error = tr("За один поиск можно проверить до 1024 адресов. Уменьшите диапазон.");
                    return {};
                }
            }
        }
    }
    if (result.isEmpty()) error = tr("Укажите адреса или подсеть для поиска.");
    return result;
}

QStringList BeamDiscovery::networks() const
{
    QStringList result;
    for (const auto& nic : QNetworkInterface::allInterfaces()) {
        if (!(nic.flags() & QNetworkInterface::IsUp) || (nic.flags() & QNetworkInterface::IsLoopBack)) continue;
        for (const auto& entry : nic.addressEntries()) {
            if (entry.ip().protocol() != QAbstractSocket::IPv4Protocol || entry.prefixLength() < 0) continue;
            // Never imply a full /8 or Tailscale /10 is suitable for exhaustive scanning.
            const int prefix = qMax(24, entry.prefixLength());
            result.append(entry.ip().toString() + '/' + QString::number(prefix) + " — " + nic.humanReadableName());
        }
    }
    return result;
}

void BeamDiscovery::cancel()
{
    m_Busy = false; m_Queue.clear();
    const auto replies = m_Active; m_Active.clear();
    for (auto* reply : replies) { disconnect(reply, nullptr, this, nullptr); reply->abort(); reply->deleteLater(); }
    emit changed();
}

void BeamDiscovery::start(const QString& targets, int port)
{
    startSearch(targets, port, 16, 2000);
}

void BeamDiscovery::startSearch(const QString& targets, int port, int concurrency, int timeout)
{
    m_Concurrency = concurrency; m_RequestTimeout = timeout;
    cancel(); m_Results.clear(); m_Completed = m_Total = 0;
    const auto addresses = expandTargets(targets, m_Error);
    if (port < 1 || port > 65535) m_Error = tr("Порт должен быть от 1 до 65535.");
    if (!m_Error.isEmpty()) { emit changed(); return; }
    for (const auto& address : addresses) {
        QUrl url; url.setScheme("http"); url.setHost(address); url.setPort(port);
        url.setPath("/serverinfo"); m_Queue.enqueue(url);
    }
    m_Total = m_Queue.size(); m_Busy = true; emit changed(); pump();
}

void BeamDiscovery::startLocal(const QStringList& targets)
{
    // No recurring scan. At most four local /24 ranges, only on explicit refresh.
    startSearch(targets.join(','), 49000, 32, 800);
}

QString BeamDiscovery::localTarget(const QHostAddress& address, int prefix)
{
    if (address.protocol() != QAbstractSocket::IPv4Protocol || prefix < 0 || prefix > 32 ||
        !(address.isInSubnet(QHostAddress("10.0.0.0"), 8) ||
          address.isInSubnet(QHostAddress("172.16.0.0"), 12) ||
          address.isInSubnet(QHostAddress("192.168.0.0"), 16))) return {};
    const int boundedPrefix = qMax(24, prefix);
    const quint32 mask = boundedPrefix == 32 ? 0xffffffffu : 0xffffffffu << (32 - boundedPrefix);
    return QHostAddress(address.toIPv4Address() & mask).toString() + '/' + QString::number(boundedPrefix);
}

QStringList BeamDiscovery::localTargets() const
{
    QStringList result;
    for (const auto& nic : QNetworkInterface::allInterfaces()) {
        if (!(nic.flags() & QNetworkInterface::IsUp) || !(nic.flags() & QNetworkInterface::IsRunning) ||
            (nic.flags() & (QNetworkInterface::IsLoopBack | QNetworkInterface::IsPointToPoint)) ||
            (nic.type() != QNetworkInterface::Ethernet && nic.type() != QNetworkInterface::Wifi)) continue;
        const auto name = (nic.name() + ' ' + nic.humanReadableName()).toLower();
        bool virtualNetwork = false;
        for (const auto* hint : {"virtual", "vmware", "hyper-v", "radmin", "tailscale", "zerotier", "wireguard", "vpn", "easytier", "hamachi"})
            virtualNetwork |= name.contains(QLatin1String(hint));
        if (virtualNetwork) continue;
        for (const auto& entry : nic.addressEntries()) {
            const auto target = localTarget(entry.ip(), entry.prefixLength());
            if (!target.isEmpty() && !result.contains(target)) result.append(target);
            if (result.size() == 4) return result; // At most 4 × 254 addresses; VPN peers use explicit search.
        }
    }
    return result;
}

void BeamDiscovery::pump()
{
    while (m_Busy && m_Active.size() < m_Concurrency && !m_Queue.isEmpty()) {
        const auto url = m_Queue.dequeue();
        QNetworkRequest request(url);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        request.setTransferTimeout(m_RequestTimeout);
        auto* reply = m_Network.get(request); m_Active.insert(reply);
        // Bound both total request time (including connection) and response bytes.
        QTimer::singleShot(m_RequestTimeout, reply, [reply] { if (reply->isRunning()) reply->abort(); });
        connect(reply, &QNetworkReply::readyRead, this, [reply] { if (reply->bytesAvailable() > 65536) reply->abort(); });
        connect(reply, &QNetworkReply::finished, this, [this, reply, url] {
            m_Active.remove(reply); m_Completed++;
            if (reply->error() == QNetworkReply::NoError && reply->bytesAvailable() <= 65536 &&
                reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200) {
                QXmlStreamReader xml(reply->readAll());
                QString name, uuid, beam; bool rootOk = false;
                while (!xml.atEnd()) {
                    xml.readNext(); if (!xml.isStartElement()) continue;
                    if (xml.name() == QLatin1String("root")) rootOk = xml.attributes().value("status_code") == QLatin1String("200");
                    else if (xml.name() == QLatin1String("hostname")) name = xml.readElementText();
                    else if (xml.name() == QLatin1String("uniqueid")) uuid = xml.readElementText();
                    else if (xml.name() == QLatin1String("BeamServer")) beam = xml.readElementText();
                }
                if (!xml.hasError() && rootOk && !uuid.isEmpty() && !beam.isEmpty() && beam != QLatin1String("0")) {
                    bool known = false;
                    for (const auto& item : m_Results) if (item.toMap().value("uuid").toString() == uuid) known = true;
                    if (!known) {
                        const QString address = url.host().contains(':') ? '[' + url.host() + ']' : url.host();
                        m_Results.append(QVariantMap{{"name", name.left(128)}, {"uuid", uuid},
                                                     {"address", address + ':' + QString::number(url.port())}});
                        emit found(name.left(128), QHostAddress(url.host()), quint16(url.port()));
                    }
                }
            }
            reply->deleteLater();
            if (m_Busy && m_Queue.isEmpty() && m_Active.isEmpty()) {
                m_Busy = false;
                emit finished();
            }
            emit changed(); pump();
        });
    }
}
