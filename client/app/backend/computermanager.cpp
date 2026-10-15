#include "computermanager.h"
#include "beamhostidentity.h"
#include "beampollwake.h"
#include "boxartmanager.h"
#include "nvhttp.h"
#include "nvpairingmanager.h"

#include <Limelight.h>
#include <QtEndian>

#include <QThread>
#include <QThreadPool>
#include <QCoreApplication>
#include <QRandomGenerator>
#include <QNetworkInterface>
#include <QElapsedTimer>
#include <qmdnsengine/message.h>
#include <qmdnsengine/query.h>
#include <qmdnsengine/dns.h>

namespace {

// Beam: VPN-like interface, using the same hints as NvComputer's reachability check.
bool isVpnLikeInterface(const QNetworkInterface& nic)
{
    if (nic.type() == QNetworkInterface::Virtual || nic.type() == QNetworkInterface::Ppp) {
        return true;
    }
    if (nic.flags() & QNetworkInterface::IsPointToPoint) {
        return true;
    }
    if (nic.maximumTransmissionUnit() != 0 && nic.maximumTransmissionUnit() < 1500) {
        return true;
    }
    if (nic.name().startsWith("iftype53_") || nic.name().startsWith("iftype131_")) {
        return true;
    }
    if (nic.hardwareAddress().startsWith("00:FF", Qt::CaseInsensitive)) {
        return true;
    }
    const QString name = nic.humanReadableName();
    return name.contains("VPN", Qt::CaseInsensitive) ||
           name.contains("Radmin", Qt::CaseInsensitive) ||
           name.contains("ZeroTier", Qt::CaseInsensitive) ||
           name.contains("Tailscale", Qt::CaseInsensitive) ||
           name.contains("WireGuard", Qt::CaseInsensitive) ||
           name.contains("Hamachi", Qt::CaseInsensitive);
}

// Beam: how good an IPv4 address of the host is for reaching it from here.
// 0 - on one of our LAN subnets, 1 - on a subnet we only share over a VPN,
// 2 - anything else (routed). A host usually announces all of its addresses
// (LAN, Radmin, VirtualBox, Hyper-V...) and the first one is often not the
// one to use: over a relayed VPN the stream collapses.
int rankHostAddress(const QHostAddress& address, const QList<QNetworkInterface>& interfaces)
{
    bool onLinkVpn = false;
    for (const QNetworkInterface& nic : interfaces) {
        if ((nic.flags() & QNetworkInterface::IsUp) == 0 ||
                (nic.flags() & QNetworkInterface::IsLoopBack) != 0) {
            continue;
        }

        const auto entries = nic.addressEntries();
        for (const QNetworkAddressEntry& entry : entries) {
            if (entry.ip().protocol() != QAbstractSocket::IPv4Protocol || entry.prefixLength() <= 0) {
                continue;
            }
            // Our own address: e.g. VirtualBox gives every machine 192.168.56.1
            if (entry.ip() == address || !address.isInSubnet(entry.ip(), entry.prefixLength())) {
                continue;
            }
            if (isVpnLikeInterface(nic)) {
                onLinkVpn = true;
            }
            else {
                return 0;
            }
        }
    }
    return onLinkVpn ? 1 : 2;
}

}

#define SER_HOSTS "hosts"
#define SER_HOSTS_BACKUP "hostsbackup"

class PcMonitorThread : public ComputerPollingThread
{
    Q_OBJECT

#define TRIES_BEFORE_OFFLINING 2
#define POLLS_PER_APPLIST_FETCH 10

public:
    PcMonitorThread(NvComputer* computer, QAtomicInteger<int>* previewsEnabled)
        : m_Computer(computer), m_PreviewsEnabled(previewsEnabled)
    {
        setObjectName("Polling thread for " + computer->name);
    }

    void refresh() override { m_Wakeup.refresh(); }
    void interruptPolling() override { requestInterruption(); m_Wakeup.stop(); }

private:
    bool tryPollComputer(QNetworkAccessManager* nam, NvAddress address, bool& changed, bool& pingChanged)
    {
        NvHTTP http(address, 0, m_Computer->serverCert, !m_Computer->isNvidiaServerSoftware, nam);

        QElapsedTimer latency;
        latency.start();
        QString serverInfo;
        try {
            serverInfo = http.getServerInfo(NvHTTP::NvLogLevel::NVLL_NONE, true);
        } catch (...) {
            return false;
        }

        NvComputer newState(http, serverInfo);
        newState.beamPingMs = static_cast<int>(latency.elapsed());

        // Ensure the machine that responded is the one we intended to contact
        if (m_Computer->uuid != newState.uuid) {
            qInfo() << "Found unexpected PC" << newState.name << "looking for" << m_Computer->name;
            return false;
        }

        changed = m_Computer->update(newState, &pingChanged);
        return true;
    }

    bool updateAppList(QNetworkAccessManager* nam, bool& changed)
    {
        NvHTTP http(m_Computer, nam);

        QVector<NvApp> appList;

        try {
            appList = http.getAppList();
            if (appList.isEmpty()) {
                return false;
            }
        } catch (...) {
            return false;
        }

        QWriteLocker lock(&m_Computer->lock);
        changed = m_Computer->updateAppList(appList);
        return true;
    }

    // A small, low-frequency preview uses the existing low-priority polling thread.
    void updatePreview(QNetworkAccessManager* nam, bool& changed)
    {
        int appId = 0;
        {
            QReadLocker lock(&m_Computer->lock);
            for (const auto& app : m_Computer->appList) {
                if (!app.hidden && !app.beamVirtual) {
                    if (appId == 0 || app.beamPrimary) appId = app.id;
                    if (app.beamPrimary) break;
                }
            }
        }
        if (appId == 0) {
            QWriteLocker lock(&m_Computer->lock);
            changed |= !m_Computer->beamPreview.isEmpty();
            m_Computer->beamPreview.clear(); m_Computer->beamPreviewAppId = 0;
            return;
        }
        try {
            NvHTTP http(m_Computer, nam);
            const auto jpeg = http.beamGetPreview(appId);
            if (jpeg.isEmpty()) return;
            const auto image = "data:image/jpeg;base64," + QString::fromLatin1(jpeg.toBase64());
            QWriteLocker lock(&m_Computer->lock);
            changed |= m_Computer->beamPreview != image;
            m_Computer->beamPreview = image; m_Computer->beamPreviewAppId = appId;
        } catch (...) {
            // A revoked login or display must not retain a stale screen on the card.
            QWriteLocker lock(&m_Computer->lock);
            changed |= !m_Computer->beamPreview.isEmpty();
            m_Computer->beamPreview.clear(); m_Computer->beamPreviewAppId = 0;
        }
    }

    void run() override
    {
        // Reduce the power and performance impact of our
        // computer status polling while it's running.
        setPriority(QThread::LowPriority);
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
        setServiceLevel(QThread::QualityOfService::Eco);
#endif

        // Share the QNetworkAccessManager to conserve resources when polling.
        // Each instance creates a worker thread, so sharing them ensures that
        // we are not spamming a new thread for every single polling attempt.
        //
        // Since QThread inherit the priority of the current thread, this also
        // ensures that the NAM's worker thread will inherit our lower priority.
        QNetworkAccessManager nam;

        // Always fetch the applist the first time
        QElapsedTimer previewTimer;
        previewTimer.start();
        qint64 lastPreview = -15000;
        int pollsSinceLastAppListFetch = POLLS_PER_APPLIST_FETCH;
        while (!isInterruptionRequested()) {
            if (m_Wakeup.takeRefresh()) pollsSinceLastAppListFetch = POLLS_PER_APPLIST_FETCH;
            bool stateChanged = false;
            bool pingChanged = false;
            bool online = false;
            bool wasOnline = m_Computer->state == NvComputer::CS_ONLINE;
            for (int i = 0; i < (wasOnline ? TRIES_BEFORE_OFFLINING : 1) && !online; i++) {
                for (auto& address : m_Computer->uniqueAddresses()) {
                    if (isInterruptionRequested()) {
                        return;
                    }

                    if (tryPollComputer(&nam, address, stateChanged, pingChanged)) {
                        if (!wasOnline) {
                            qInfo() << m_Computer->name << "is now online at" << m_Computer->activeAddress.toString();
                        }
                        online = true;
                        break;
                    }
                }
            }

            // Check if we failed after all retry attempts
            // Note: we don't need to acquire the read lock here,
            // because we're on the writing thread.
            if (!online && m_Computer->state != NvComputer::CS_OFFLINE) {
                qInfo() << m_Computer->name << "is now offline";
                m_Computer->state = NvComputer::CS_OFFLINE;
                stateChanged = true;
            }

            // Grab the applist if it's empty or it's been long enough that we need to refresh
            pollsSinceLastAppListFetch++;
            if (m_Computer->state == NvComputer::CS_ONLINE &&
                    m_Computer->pairState == NvComputer::PS_PAIRED &&
                    (m_Computer->appList.isEmpty() || pollsSinceLastAppListFetch >= POLLS_PER_APPLIST_FETCH)) {
                // Notify prior to the app list poll since it may take a while, and we don't
                // want to delay onlining of a machine, especially if we already have a cached list.
                if (stateChanged) {
                    emit computerStateChanged(m_Computer);
                    stateChanged = false;
                }

                if (updateAppList(&nam, stateChanged)) {
                    pollsSinceLastAppListFetch = 0;
                }
            }

            if (m_PreviewsEnabled->loadAcquire() && m_Computer->state == NvComputer::CS_ONLINE &&
                    m_Computer->isBeamServer && m_Computer->beamPreviewSupported &&
                    m_Computer->pairState == NvComputer::PS_PAIRED &&
                    (m_Computer->beamActiveSessions == 0 ||
                     (m_Computer->beamActiveSessions < 0 && m_Computer->currentGameId == 0)) &&
                    previewTimer.elapsed() - lastPreview >= 15000) {
                lastPreview = previewTimer.elapsed();
                updatePreview(&nam, stateChanged);
            }

            if (stateChanged) {
                // Tell anyone listening that we've changed state
                emit computerStateChanged(m_Computer);
            }
            else if (pingChanged) {
                // Only the measured ping: no host reconciliation, saving or full card refresh
                emit computerPingChanged(m_Computer);
            }

            if (!m_Wakeup.wait(3000)) break;
        }
    }

signals:
   void computerStateChanged(NvComputer* computer);
   void computerPingChanged(NvComputer* computer);

private:
    NvComputer* m_Computer;
    QAtomicInteger<int>* m_PreviewsEnabled;
    BeamPollWake m_Wakeup;
};

ComputerManager::ComputerManager(StreamingPreferences* prefs)
    : m_Prefs(prefs),
      m_PollingRef(0),
      m_MdnsBrowser(nullptr),
      m_CompatFetcher(nullptr),
      m_NeedsDelayedFlush(false)
{
    QSettings settings;

    m_RefreshTimer.setSingleShot(true);
    connect(&m_RefreshTimer, &QTimer::timeout, this, &ComputerManager::cancelRefresh);
    connect(&m_Discovery, &BeamDiscovery::found, this, [this](const QString& name, const QHostAddress& address, quint16 port) {
        if (m_Refreshing && m_RefreshAdded++ < 32) addNewHost(NvAddress(address, port), true, name);
    });
    connect(&m_Discovery, &BeamDiscovery::finished, this, [this] {
        if (m_Refreshing) m_RefreshTimer.start(2000); // Give verified additions/mDNS a short settling window.
    });

    // If there's a hosts backup copy, we must have failed to commit
    // a previous update before exiting. Restore the backup now.
    int hosts = settings.beginReadArray(SER_HOSTS_BACKUP);
    if (hosts == 0) {
        // If there's no host backup, read from the primary location.
        settings.endArray();
        hosts = settings.beginReadArray(SER_HOSTS);
    }

    // Inflate our hosts from QSettings
    for (int i = 0; i < hosts; i++) {
        settings.setArrayIndex(i);
        NvComputer* computer = new NvComputer(settings);
        const auto auxiliaryHost = qEnvironmentVariable("BEAM_AUXILIARY_HOST");
        if (qEnvironmentVariableIntValue("BEAM_AUXILIARY_WINDOW") == 1 &&
            !auxiliaryHost.isEmpty() && computer->uuid != auxiliaryHost) {
            delete computer;
            continue;
        }
        m_KnownHosts[computer->uuid] = computer;
        m_LastSerializedHosts[computer->uuid] = *computer;
    }
    settings.endArray();

    // Fetch latest compatibility data asynchronously
    m_CompatFetcher.start();

    // Start the delayed flush thread to handle saveHosts() calls
    m_DelayedFlushThread = new DelayedFlushThread(this);
    m_DelayedFlushThread->start();

    // To quit in a timely manner, we must block additional requests
    // after we receive the aboutToQuit() signal. This is necessary
    // because NvHTTP uses aboutToQuit() to abort requests in progress
    // while quitting, however this is a one time signal - additional
    // requests would not be aborted and block termination.
    connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, this, &ComputerManager::handleAboutToQuit);
    connect(this, &ComputerManager::pairingCompleted, this, [this](NvComputer* computer, const QString& error) {
        if (error.isEmpty()) handleComputerStateChanged(computer);
    });
}

ComputerManager::~ComputerManager()
{
    // Stop the delayed flush thread before acquiring the lock in write mode
    // to avoid deadlocking with a flush that needs the lock in read mode.
    {
        // Wake the delayed flush thread
        m_DelayedFlushThread->requestInterruption();
        m_DelayedFlushCondition.wakeOne();

        // Wait for it to terminate (and finish any pending flush)
        m_DelayedFlushThread->wait();
        delete m_DelayedFlushThread;

        // Delayed flushes should have completed by now
        Q_ASSERT(!m_NeedsDelayedFlush);
    }

    QWriteLocker lock(&m_Lock);

    // Delete machines that haven't been resolved yet
    while (!m_PendingResolution.isEmpty()) {
        MdnsPendingComputer* computer = m_PendingResolution.first();
        delete computer;
        m_PendingResolution.removeFirst();
    }

    // Delete the browser to stop discovery
    delete m_MdnsBrowser;
    m_MdnsBrowser = nullptr;
    delete m_BeamLegacyBrowser;
    m_BeamLegacyBrowser = nullptr;

    // Interrupt polling
    for (ComputerPollingEntry* entry : std::as_const(m_PollEntries)) {
        entry->interrupt();
    }

    // Delete all polling entries (and associated threads)
    for (ComputerPollingEntry* entry : std::as_const(m_PollEntries)) {
        delete entry;
    }

    for (auto* entry : std::as_const(m_ReplacedPollEntries)) delete entry;
    for (auto* computer : std::as_const(m_ReplacedHosts)) delete computer;

    // Destroy all NvComputer objects now that polling is halted
    for (NvComputer* computer : std::as_const(m_KnownHosts)) {
        delete computer;
    }
}

void DelayedFlushThread::run() {
    for (;;) {
        // Wait for a delayed flush request or an interruption
        {
            QMutexLocker locker(&m_ComputerManager->m_DelayedFlushMutex);

            while (!QThread::currentThread()->isInterruptionRequested() && !m_ComputerManager->m_NeedsDelayedFlush) {
                m_ComputerManager->m_DelayedFlushCondition.wait(&m_ComputerManager->m_DelayedFlushMutex);
            }

            // Bail without flushing if we woke up for an interruption alone.
            // If we have both an interruption and a flush request, do the flush.
            if (!m_ComputerManager->m_NeedsDelayedFlush) {
                Q_ASSERT(QThread::currentThread()->isInterruptionRequested());
                break;
            }

            // Reset the delayed flush flag to ensure any racing saveHosts() call will set it again
            m_ComputerManager->m_NeedsDelayedFlush = false;

            // Update the last serialized hosts map under the delayed flush mutex
            m_ComputerManager->m_LastSerializedHosts.clear();
            for (const NvComputer* computer : std::as_const(m_ComputerManager->m_KnownHosts)) {
                // Copy the current state of the NvComputer to allow us to check later if we need
                // to serialize it again when attribute updates occur.
                QReadLocker computerLock(&computer->lock);
                m_ComputerManager->m_LastSerializedHosts[computer->uuid] = *computer;
            }
        }

        // Perform the flush
        {
            QSettings settings;

            // First, write to the backup location
            settings.beginWriteArray(SER_HOSTS_BACKUP);
            {
                QReadLocker lock(&m_ComputerManager->m_Lock);
                int i = 0;
                for (const NvComputer* computer : std::as_const(m_ComputerManager->m_KnownHosts)) {
                    settings.setArrayIndex(i++);
                    computer->serialize(settings, false);
                }
            }
            settings.endArray();

            // Next, write to the primary location
            settings.remove(SER_HOSTS);
            settings.beginWriteArray(SER_HOSTS);
            {
                QReadLocker lock(&m_ComputerManager->m_Lock);
                int i = 0;
                for (const NvComputer* computer : std::as_const(m_ComputerManager->m_KnownHosts)) {
                    settings.setArrayIndex(i++);
                    computer->serialize(settings, true);
                }
            }
            settings.endArray();

            // Finally, delete the backup copy
            settings.remove(SER_HOSTS_BACKUP);
        }
    }
}

void ComputerManager::saveHosts()
{
    // Extra screen workers read the shared profile, but never flush a stale host list over it.
    if (qEnvironmentVariableIntValue("BEAM_AUXILIARY_WINDOW") == 1) return;
    Q_ASSERT(m_DelayedFlushThread != nullptr && m_DelayedFlushThread->isRunning());

    // Punt to a worker thread because QSettings on macOS can take ages (> 500 ms)
    // to persist our host list to disk (especially when a host has a bunch of apps).
    QMutexLocker locker(&m_DelayedFlushMutex);
    m_NeedsDelayedFlush = true;
    m_DelayedFlushCondition.wakeOne();
}

QHostAddress ComputerManager::getBestGlobalAddressV6(QVector<QHostAddress> &addresses)
{
    for (const QHostAddress& address : addresses) {
        if (address.protocol() == QAbstractSocket::IPv6Protocol) {
            if (address.isInSubnet(QHostAddress("fe80::"), 10)) {
                // Link-local
                continue;
            }

            if (address.isInSubnet(QHostAddress("fec0::"), 10)) {
                qInfo() << "Ignoring site-local address:" << address;
                continue;
            }

            if (address.isInSubnet(QHostAddress("fc00::"), 7)) {
                qInfo() << "Ignoring ULA:" << address;
                continue;
            }

            if (address.isInSubnet(QHostAddress("2002::"), 16)) {
                qInfo() << "Ignoring 6to4 address:" << address;
                continue;
            }

            if (address.isInSubnet(QHostAddress("2001::"), 32)) {
                qInfo() << "Ignoring Teredo address:" << address;
                continue;
            }

            return address;
        }
    }

    return QHostAddress();
}

void ComputerManager::startPolling()
{
    QWriteLocker lock(&m_Lock);

    if (++m_PollingRef > 1) {
        return;
    }

    if (m_Prefs->enableMdns) {
        // Start an MDNS query for GameStream hosts
        m_MdnsServer.reset(new QMdnsEngine::Server());
        m_MdnsBrowser = new QMdnsEngine::Browser(m_MdnsServer.data(), BeamDiscoveryService);
        m_BeamLegacyBrowser = new QMdnsEngine::Browser(m_MdnsServer.data(), BeamLegacyDiscoveryService);
        connect(m_MdnsServer.data(), &QMdnsEngine::Server::error, this, [](const QString& error) {
            qWarning() << "mDNS discovery:" << error;
        });
        auto discovered = [this](const QMdnsEngine::Service& service) {
            for (auto* pending : std::as_const(m_PendingResolution)) {
                if (pending->hostname() == service.hostname() && pending->port() == service.port()) return;
            }
            qInfo() << "Discovered mDNS host:" << service.hostname();

            MdnsPendingComputer* pendingComputer = new MdnsPendingComputer(m_MdnsServer, service);
            connect(pendingComputer, &MdnsPendingComputer::resolvedHost,
                    this, &ComputerManager::handleMdnsServiceResolved);
            m_PendingResolution.append(pendingComputer);
        };
        connect(m_MdnsBrowser, &QMdnsEngine::Browser::serviceAdded, this, discovered);
        connect(m_BeamLegacyBrowser, &QMdnsEngine::Browser::serviceAdded, this, discovered);
    }
    else {
        qWarning() << "mDNS is disabled by user preference";
    }

    // Start polling threads for each known host
    QMapIterator<QString, NvComputer*> i(m_KnownHosts);
    while (i.hasNext()) {
        i.next();
        startPollingComputer(i.value());
    }
}

bool ComputerManager::refreshComputers()
{
    if (m_Refreshing || m_Discovery.busy()) return false;
    {
        QReadLocker lock(&m_Lock);
        if (m_PollingRef == 0) return false;
        for (auto* entry : std::as_const(m_PollEntries)) entry->refresh();
        if (m_MdnsServer) {
            QMdnsEngine::Message message;
            for (const auto* service : {BeamDiscoveryService, BeamLegacyDiscoveryService}) {
                QMdnsEngine::Query query; query.setName(service); query.setType(QMdnsEngine::PTR);
                message.addQuery(query);
            }
            m_MdnsServer->sendMessageToAll(message);
        }
    }
    m_Refreshing = true; m_RefreshAdded = 0;
    const auto targets = m_Discovery.localTargets();
    m_RefreshTimer.start(targets.isEmpty() ? 2000 : 35000);
    if (!targets.isEmpty()) m_Discovery.startLocal(targets);
    emit refreshChanged();
    return true;
}

void ComputerManager::cancelRefresh()
{
    if (!m_Refreshing) return;
    m_Refreshing = false; m_RefreshTimer.stop();
    m_Discovery.cancel();
    emit refreshChanged();
}

// Must hold m_Lock for write
void ComputerManager::startPollingComputer(NvComputer* computer)
{
    if (m_PollingRef == 0) {
        return;
    }

    ComputerPollingEntry* pollingEntry;

    if (!m_PollEntries.contains(computer->uuid)) {
        pollingEntry = m_PollEntries[computer->uuid] = new ComputerPollingEntry();
    }
    else {
        pollingEntry = m_PollEntries[computer->uuid];
    }

    if (!pollingEntry->isActive()) {
        PcMonitorThread* thread = new PcMonitorThread(computer, &m_BeamPreviewsEnabled);
        connect(thread, &PcMonitorThread::computerStateChanged,
                this, &ComputerManager::handleComputerStateChanged);
        connect(thread, &PcMonitorThread::computerPingChanged,
                this, &ComputerManager::computerPingChanged);
        pollingEntry->setActiveThread(thread);
        thread->start();
    }
}

void ComputerManager::handleMdnsServiceResolved(MdnsPendingComputer* computer,
                                                QVector<QHostAddress>& addresses)
{
    QHostAddress v6Global = getBestGlobalAddressV6(addresses);
    bool added = false;

    // Beam: try the host's IPv4 addresses best first (same LAN, then shared VPN,
    // then the rest) instead of whichever one mDNS listed first.
    QVector<QHostAddress> v4Addresses;
    for (const QHostAddress& address : std::as_const(addresses)) {
        if (address.protocol() == QAbstractSocket::IPv4Protocol) {
            v4Addresses.append(address);
        }
    }
    if (v4Addresses.size() > 1) {
        // One fresh adapter snapshot per discovery, rather than two OS queries
        // for every sort comparison. Never retain it across VPN changes.
        const auto interfaces = QNetworkInterface::allInterfaces();
        QHash<QHostAddress, int> ranks;
        for (const auto& address : std::as_const(v4Addresses))
            ranks.insert(address, rankHostAddress(address, interfaces));
        std::stable_sort(v4Addresses.begin(), v4Addresses.end(), [&ranks](const QHostAddress& a, const QHostAddress& b) {
            return ranks.value(a) < ranks.value(b);
        });
    }

    // Add the host using the IPv4 address
    if (!v4Addresses.isEmpty()) {
        QVector<NvAddress> fallbacks;
        for (int i = 1; i < v4Addresses.size(); i++) {
            fallbacks.append(NvAddress(v4Addresses[i], computer->port()));
        }

        // NB: We don't just call addNewHost() here with v6Global because the IPv6
        // address may not be reachable (if the user hasn't installed the IPv6 helper yet
        // or if this host lacks outbound IPv6 capability). We want to add IPv6 even if
        // it's not currently reachable.
        addNewHost(NvAddress(v4Addresses.first(), computer->port()),
                   true, computer->hostname(),
                   NvAddress(v6Global, computer->port()),
                   fallbacks);
        added = true;
    }

    if (!added) {
        // If we get here, there wasn't an IPv4 address so we'll do it v6-only
        for (const QHostAddress& address : std::as_const(addresses)) {
            if (address.protocol() == QAbstractSocket::IPv6Protocol) {
                // Use a link-local or site-local address for the "local address"
                if (address.isInSubnet(QHostAddress("fe80::"), 10) ||
                        address.isInSubnet(QHostAddress("fec0::"), 10) ||
                        address.isInSubnet(QHostAddress("fc00::"), 7)) {
                    addNewHost(NvAddress(address, computer->port()),
                               true, computer->hostname(),
                               NvAddress(v6Global, computer->port()));
                    break;
                }
            }
        }
    }

    m_PendingResolution.removeOne(computer);
    computer->deleteLater();
}

void ComputerManager::saveHost(NvComputer *computer)
{
    // If no serializable properties changed, don't bother saving hosts
    QMutexLocker lock(&m_DelayedFlushMutex);
    QReadLocker computerLock(&computer->lock);
    if (!m_LastSerializedHosts.value(computer->uuid).isEqualSerialized(*computer)) {
        // Queue a request for a delayed flush to QSettings outside of the lock
        computerLock.unlock();
        lock.unlock();
        saveHosts();
    }
}

void ComputerManager::handleComputerStateChanged(NvComputer* computer)
{
    {
        QReadLocker lock(&m_Lock);
        // Late events from a replaced identity must not bring its card back.
        if (!m_KnownHosts.values().contains(computer)) return;
    }
    reconcileHosts();
    emit computerStateChanged(computer);

    if (computer->pendingQuit && computer->currentGameId == 0) {
        computer->pendingQuit = false;
        emit quitAppCompleted(QVariant());
    }

    // Save updates to this host
    saveHost(computer);
}

void ComputerManager::reconcileHosts()
{
    bool changed = false;
    {
        QWriteLocker lock(&m_Lock);
        const auto hosts = m_KnownHosts.values();
        for (auto* replacement : hosts) {
            NvComputer current;
            { QReadLocker hostLock(&replacement->lock); current = *replacement; }
            // Require a new, independently pinned login before retiring an old identity.
            if (!current.isBeamServer || current.state != NvComputer::CS_ONLINE ||
                current.pairState != NvComputer::PS_PAIRED || current.serverCert.isNull()) continue;
            for (auto* previous : hosts) {
                if (previous == replacement || !m_KnownHosts.contains(previous->uuid)) continue;
                NvComputer old;
                { QReadLocker hostLock(&previous->lock); old = *previous; }
                if (old.state != NvComputer::CS_OFFLINE ||
                    !beamSameHost(old.macAddress, current.macAddress,
                        {old.localAddress, old.manualAddress, old.ipv6Address},
                        {current.localAddress, current.manualAddress, current.ipv6Address, current.activeAddress})) continue;
                if (old.hasCustomName && !current.hasCustomName) {
                    QWriteLocker hostLock(&replacement->lock);
                    replacement->name = old.name; replacement->hasCustomName = true;
                }
                auto* entry = m_PollEntries.take(old.uuid);
                if (entry) { entry->interrupt(); m_ReplacedPollEntries.append(entry); }
                m_KnownHosts.remove(old.uuid);
                m_ReplacedHosts.append(previous);
                qInfo() << "Replaced reinstalled Beam host" << old.uuid << "with" << current.uuid;
                changed = true;
            }
        }
    }
    if (changed) saveHosts();
}

QVector<NvComputer*> ComputerManager::getComputers()
{
    QReadLocker lock(&m_Lock);

    // Return a sorted host list
    auto hosts = QVector<NvComputer*>::fromList(m_KnownHosts.values());
    std::stable_sort(hosts.begin(), hosts.end(), [](const NvComputer* host1, const NvComputer* host2) {
        return host1->name.toLower() < host2->name.toLower();
    });
    return hosts;
}

class DeferredHostDeletionTask : public QRunnable
{
public:
    DeferredHostDeletionTask(ComputerManager* cm, NvComputer* computer)
        : m_Computer(computer),
          m_ComputerManager(cm) {}

    void run()
    {
        ComputerPollingEntry* pollingEntry;

        // Only do the minimum amount of work while holding the writer lock.
        // We must release it before calling saveHosts().
        {
            QWriteLocker lock(&m_ComputerManager->m_Lock);

            pollingEntry = m_ComputerManager->m_PollEntries.take(m_Computer->uuid);

            m_ComputerManager->m_KnownHosts.remove(m_Computer->uuid);
        }

        // Persist the new host list with this computer deleted
        m_ComputerManager->saveHosts();

        // Delete the polling entry first. This will stop all polling threads too.
        delete pollingEntry;

        // Delete cached box art
        BoxArtManager::deleteBoxArt(m_Computer);

        // Finally, delete the computer itself. This must be done
        // last because the polling thread might be using it.
        delete m_Computer;
    }

private:
    NvComputer* m_Computer;
    ComputerManager* m_ComputerManager;
};

void ComputerManager::deleteHost(NvComputer* computer)
{
    // Punt to a worker thread to avoid stalling the
    // UI while waiting for the polling thread to die
    QThreadPool::globalInstance()->start(new DeferredHostDeletionTask(this, computer));
}

void ComputerManager::renameHost(NvComputer* computer, QString name)
{
    {
        QWriteLocker lock(&computer->lock);

        computer->name = name;
        computer->hasCustomName = true;
    }

    // Notify the UI of the state change
    handleComputerStateChanged(computer);
}

void ComputerManager::clientSideAttributeUpdated(NvComputer* computer)
{
    // Notify the UI of the state change
    handleComputerStateChanged(computer);
}

void ComputerManager::handleAboutToQuit()
{
    cancelRefresh();
    QReadLocker lock(&m_Lock);

    // Interrupt polling threads immediately, so they
    // avoid making additional requests while quitting
    for (ComputerPollingEntry* entry : std::as_const(m_PollEntries)) {
        entry->interrupt();
    }
}

class PendingPairingTask : public QObject, public QRunnable
{
    Q_OBJECT

public:
    PendingPairingTask(ComputerManager* computerManager, NvComputer* computer, QString user, QString password)
        : m_ComputerManager(computerManager),
          m_Computer(computer),
          m_User(user),
          m_Password(password)
    {
        connect(this, &PendingPairingTask::pairingCompleted,
                computerManager, &ComputerManager::pairingCompleted);
    }

signals:
    void pairingCompleted(NvComputer* computer, QString error);

private:
    void run()
    {
        NvPairingManager pairingManager(m_Computer);

        try {
           NvPairingManager::PairState result = pairingManager.pair(m_Computer->appVersion, m_User, m_Password, m_Computer->serverCert);
           m_Password.fill(QChar(0));
           switch (result)
           {
           case NvPairingManager::PairState::PIN_WRONG:
               emit pairingCompleted(m_Computer, tr("Неверное имя пользователя или пароль."));
               break;
           case NvPairingManager::PairState::FAILED:
               if (!m_Computer->isBeamServer) {
                   emit pairingCompleted(m_Computer, tr("Этот компьютер не является сервером Beam."));
               }
               else {
                   emit pairingCompleted(m_Computer, tr("Не удалось войти. Попробуйте ещё раз."));
               }
               break;
           case NvPairingManager::PairState::ALREADY_IN_PROGRESS:
               emit pairingCompleted(m_Computer, tr("Вход уже выполняется."));
               break;
           case NvPairingManager::PairState::PAIRED:
               // Persist the newly pinned server certificate for this host
               m_ComputerManager->saveHost(m_Computer);

               emit pairingCompleted(m_Computer, nullptr);
               break;
           }
        } catch (const GfeHttpResponseException& e) {
            QString message = QString::fromUtf8(e.getStatusMessage());
            emit pairingCompleted(m_Computer, message.isEmpty() ?
                                      tr("Сервер отказал во входе (код %1).").arg(e.getStatusCode()) :
                                      message);
        } catch (const QtNetworkReplyException& e) {
            emit pairingCompleted(m_Computer, e.toQString());
        }
    }

    ComputerManager* m_ComputerManager;
    NvComputer* m_Computer;
    QString m_User;
    QString m_Password;
};

void ComputerManager::pairHost(NvComputer* computer, QString user, QString password)
{
    // Punt to a worker thread to avoid stalling the
    // UI while waiting for the login to complete
    PendingPairingTask* pairing = new PendingPairingTask(this, computer, user, password);
    QThreadPool::globalInstance()->start(pairing);
}

class PendingLogoutTask : public QRunnable
{
public:
    PendingLogoutTask(ComputerManager* computerManager, NvComputer* computer)
        : m_ComputerManager(computerManager),
          m_Computer(computer)
    {
    }

private:
    void run()
    {
        // Ask the server to forget this device while the certificate is still pinned
        try {
            NvHTTP http(m_Computer);
            http.beamLogout();
        } catch (const GfeHttpResponseException& e) {
            qWarning() << "Logout request failed:" << e.toQString();
        } catch (const QtNetworkReplyException& e) {
            qWarning() << "Logout request failed:" << e.toQString();
        }

        {
            QWriteLocker lock(&m_Computer->lock);
            m_Computer->serverCert = QSslCertificate();
            m_Computer->pairState = NvComputer::PS_NOT_PAIRED;
            m_Computer->beamUser.clear();
            m_Computer->appList.clear();
        }

        // Notify the UI of the state change and persist it
        ComputerManager* computerManager = m_ComputerManager;
        NvComputer* computer = m_Computer;
        QMetaObject::invokeMethod(computerManager, [computerManager, computer]() {
            computerManager->handleComputerStateChanged(computer);
        }, Qt::QueuedConnection);
    }

    ComputerManager* m_ComputerManager;
    NvComputer* m_Computer;
    QAtomicInteger<int>* m_PreviewsEnabled;
};

void ComputerManager::logoutHost(NvComputer* computer)
{
    QThreadPool::globalInstance()->start(new PendingLogoutTask(this, computer));
}

class PendingQuitTask : public QObject, public QRunnable
{
    Q_OBJECT

public:
    PendingQuitTask(ComputerManager* computerManager, NvComputer* computer)
        : m_Computer(computer)
    {
        connect(this, &PendingQuitTask::quitAppFailed,
                computerManager, &ComputerManager::quitAppCompleted);
    }

signals:
    void quitAppFailed(QString error);

private:
    void run()
    {
        NvHTTP http(m_Computer);

        try {
            if (m_Computer->currentGameId != 0) {
                http.quitApp();
            }
        } catch (const GfeHttpResponseException& e) {
            {
                QWriteLocker lock(&m_Computer->lock);
                m_Computer->pendingQuit = false;
            }
            if (e.getStatusCode() == 599) {
                // 599 is a special code we make a custom message for
                emit quitAppFailed(tr("The running game wasn't started by this PC. "
                                      "You must quit the game on the host PC manually or use the device that originally started the game."));
            }
            else {
                emit quitAppFailed(e.toQString());
            }
        } catch (const QtNetworkReplyException& e) {
            {
                QWriteLocker lock(&m_Computer->lock);
                m_Computer->pendingQuit = false;
            }
            emit quitAppFailed(e.toQString());
        }
    }

    NvComputer* m_Computer;
    QAtomicInteger<int>* m_PreviewsEnabled;
};

void ComputerManager::quitRunningApp(NvComputer* computer)
{
    QWriteLocker lock(&computer->lock);
    computer->pendingQuit = true;

    PendingQuitTask* quit = new PendingQuitTask(this, computer);
    QThreadPool::globalInstance()->start(quit);
}

void ComputerManager::stopPollingAsync()
{
    cancelRefresh();
    QWriteLocker lock(&m_Lock);

    Q_ASSERT(m_PollingRef > 0);
    if (--m_PollingRef > 0) {
        return;
    }

    // Delete machines that haven't been resolved yet
    while (!m_PendingResolution.isEmpty()) {
        MdnsPendingComputer* computer = m_PendingResolution.first();
        computer->deleteLater();
        m_PendingResolution.removeFirst();
    }

    m_Discovery.cancel();

    // Delete the browser and server to stop discovery and refresh polling
    delete m_MdnsBrowser;
    m_MdnsBrowser = nullptr;
    delete m_BeamLegacyBrowser;
    m_BeamLegacyBrowser = nullptr;
    m_MdnsServer.reset();

    // Interrupt all threads, but don't wait for them to terminate
    for (ComputerPollingEntry* entry : std::as_const(m_PollEntries)) {
        entry->interrupt();
    }
}

void ComputerManager::addNewHostAndLogin(QString address, QString user, QString password)
{
    QUrl url = QUrl::fromUserInput("moonlight://" + address);
    if (url.isValid() && !url.host().isEmpty() && url.scheme() == "moonlight") {
        addNewHost(NvAddress(url.host(), url.port(DEFAULT_HTTP_PORT)), false, QString(), NvAddress(), {}, user, password);
    }
    else if (QHostAddress(address).protocol() == QAbstractSocket::IPv6Protocol) {
        addNewHost(NvAddress(address, DEFAULT_HTTP_PORT), false, QString(), NvAddress(), {}, user, password);
    }
    else {
        emit computerAddCompleted(false, false);
    }
}

void ComputerManager::addNewHostManually(QString address)
{
    QUrl url = QUrl::fromUserInput("moonlight://" + address);
    if (url.isValid() && !url.host().isEmpty() && url.scheme() == "moonlight") {
        // If there wasn't a port specified, use the default
        addNewHost(NvAddress(url.host(), url.port(DEFAULT_HTTP_PORT)), false);
    }
    else if (QHostAddress(address).protocol() == QAbstractSocket::IPv6Protocol) {
        // The user specified an IPv6 literal without URL escaping, so use the default port
        addNewHost(NvAddress(address, DEFAULT_HTTP_PORT), false);
    }
    else {
        emit computerAddCompleted(false, false);
    }
}

class PendingAddTask : public QObject, public QRunnable
{
    Q_OBJECT

public:
    PendingAddTask(ComputerManager* computerManager, QString name, NvAddress address, NvAddress mdnsIpv6Address, bool mdns,
                   QVector<NvAddress> fallbackAddresses = {}, QString loginUser = QString(), QString loginPassword = QString())
        : m_ComputerManager(computerManager),
          m_Name(name),
          m_Address(address),
          m_MdnsIpv6Address(mdnsIpv6Address),
          m_FallbackAddresses(fallbackAddresses),
          m_LoginUser(loginUser),
          m_LoginPassword(loginPassword),
          m_Mdns(mdns),
          m_AboutToQuit(false)
    {
        connect(this, &PendingAddTask::computerAddCompleted,
                computerManager, &ComputerManager::computerAddCompleted);
        connect(this, &PendingAddTask::computerStateChanged,
                computerManager, &ComputerManager::handleComputerStateChanged);
        connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit,
                this, &PendingAddTask::handleAboutToQuit);
    }

signals:
    void computerAddCompleted(QVariant success, QVariant detectedPortBlocking);

    void computerStateChanged(NvComputer* computer);

private:
    void handleAboutToQuit()
    {
        m_AboutToQuit = true;
    }

    // Beam: log in right after adding when the user gave a name and password
    void startLogin(NvComputer* computer)
    {
        if (m_LoginUser.isEmpty()) {
            return;
        }

        m_ComputerManager->pairHost(computer, m_LoginUser, m_LoginPassword);
        m_LoginPassword.fill(QChar(0));
    }

    QString fetchServerInfo(NvHTTP& http)
    {
        QString serverInfo;

        // Do nothing if we're quitting
        if (m_AboutToQuit) {
            return QString();
        }

        try {
            // There's a race condition between GameStream servers reporting presence over
            // mDNS and the HTTPS server being ready to respond to our queries. To work
            // around this issue, we will issue the request again after a few seconds if
            // we see a ServiceUnavailableError error.
            try {
                serverInfo = http.getServerInfo(NvHTTP::NVLL_VERBOSE);
            } catch (const QtNetworkReplyException& e) {
                if (e.getError() == QNetworkReply::ServiceUnavailableError) {
                    qWarning() << "Retrying request in 5 seconds after ServiceUnavailableError";
                    QThread::sleep(5);
                    serverInfo = http.getServerInfo(NvHTTP::NVLL_VERBOSE);
                    qInfo() << "Retry successful";
                }
                else {
                    // Rethrow other errors
                    throw e;
                }
            }
            return serverInfo;
        } catch (...) {
            if (!m_Mdns) {
                unsigned int portTestResult;

                if (m_ComputerManager->m_Prefs->detectNetworkBlocking) {
                    // We failed to connect to the specified PC. Let's test to make sure this network
                    // isn't blocking Moonlight, so we can tell the user about it.
                    portTestResult = LiTestClientConnectivity("qt.conntest.moonlight-stream.org", 443,
                                                              ML_PORT_FLAG_TCP_47984 | ML_PORT_FLAG_TCP_47989);
                }
                else {
                    portTestResult = 0;
                }

                emit computerAddCompleted(false, portTestResult != 0 && portTestResult != ML_TEST_RESULT_INCONCLUSIVE);
            }
            return QString();
        }
    }

    void run()
    {
        // Use the placeholder UID for the initial poll, then we'll switch to the real one if it's not GFE
        NvHTTP http(m_Address, 0, QSslCertificate(), false);

        if (m_Mdns) {
            if (m_MdnsIpv6Address.isNull()) {
                qInfo() << "Processing new PC" << m_Name << "from mDNS with local address" << m_Address.toString();
            }
            else {
                qInfo() << "Processing new PC" << m_Name << "from mDNS with local address" << m_Address.toString()
                        << "and IPv6 address" << m_MdnsIpv6Address.toString();
            }
        }
        else {
            qInfo() << "Processing new PC at" << m_Address.toString() << "from user";
        }

        // Perform initial serverinfo fetch over HTTP since we don't know which cert to use
        QString serverInfo = fetchServerInfo(http);
        for (int i = 0; serverInfo.isEmpty() && i < m_FallbackAddresses.size(); i++) {
            // Beam: the best-ranked address did not answer, try the next one
            qInfo() << "Trying next address of" << m_Name << ":" << m_FallbackAddresses[i].toString();
            http.setAddress(m_FallbackAddresses[i]);
            serverInfo = fetchServerInfo(http);
            if (!serverInfo.isEmpty()) {
                m_Address = m_FallbackAddresses[i];
            }
        }
        if (serverInfo.isEmpty() && !m_MdnsIpv6Address.isNull()) {
            // Retry using the global IPv6 address if the IPv4 or link-local IPv6 address fails
            http.setAddress(m_MdnsIpv6Address);
            serverInfo = fetchServerInfo(http);
        }
        if (serverInfo.isEmpty()) {
            return;
        }

        // Create initial newComputer using HTTP serverinfo with no pinned cert
        NvComputer* newComputer = new NvComputer(http, serverInfo);
        if (m_Mdns && !newComputer->isBeamServer) { delete newComputer; return; }
        http.setTrueUid(!newComputer->isNvidiaServerSoftware);

        // Check if we have a record of this host UUID to pull the pinned cert
        NvComputer* existingComputer;
        {
            QReadLocker lock(&m_ComputerManager->m_Lock);
            existingComputer = m_ComputerManager->m_KnownHosts.value(newComputer->uuid);
            if (existingComputer != nullptr) {
                http.setServerCert(existingComputer->serverCert);
            }
        }

        // Fetch serverinfo again over HTTPS with the pinned cert
        if (existingComputer != nullptr) {
            Q_ASSERT(http.httpsPort() != 0);
            serverInfo = fetchServerInfo(http);
            if (serverInfo.isEmpty()) {
                return;
            }

            // Update the polled computer with the HTTPS information
            NvComputer httpsComputer(http, serverInfo);
            newComputer->update(httpsComputer);
        }

        // Update addresses depending on the context
        if (m_Mdns) {
            // Only update local address if we actually reached the PC via this address.
            // If we reached it via the IPv6 address after the local address failed,
            // don't store the non-working local address.
            if (http.address() == m_Address) {
                newComputer->localAddress = m_Address;
            }

            // Get the WAN IP address using STUN if we're on mDNS over IPv4
            if (QHostAddress(newComputer->localAddress.address()).protocol() == QAbstractSocket::IPv4Protocol) {
                quint32 addr;
                int err = LiFindExternalAddressIP4("stun.moonlight-stream.org", 3478, &addr);
                if (err == 0) {
                    newComputer->setRemoteAddress(QHostAddress(qFromBigEndian(addr)));
                }
                else {
                    qWarning() << "STUN failed to get WAN address:" << err;
                }
            }

            if (!m_MdnsIpv6Address.isNull()) {
                Q_ASSERT(QHostAddress(m_MdnsIpv6Address.address()).protocol() == QAbstractSocket::IPv6Protocol);
                newComputer->ipv6Address = m_MdnsIpv6Address;
            }
        }
        else {
            newComputer->manualAddress = m_Address;
        }

        QHostAddress hostAddress(m_Address.address());
        bool addressIsSiteLocalV4 =
                hostAddress.isInSubnet(QHostAddress("10.0.0.0"), 8) ||
                hostAddress.isInSubnet(QHostAddress("172.16.0.0"), 12) ||
                hostAddress.isInSubnet(QHostAddress("192.168.0.0"), 16);

        {
            // Check if this PC already exists using opportunistic read lock
            m_ComputerManager->m_Lock.lockForRead();
            NvComputer* existingComputer = m_ComputerManager->m_KnownHosts.value(newComputer->uuid);

            // If it doesn't already exist, convert to a write lock in preparation for updating.
            //
            // NB: ComputerManager's lock protects the host map itself, not the elements inside.
            // Those are protected by their individual locks. Since we only mutate the map itself
            // when the PC doesn't exist, we need the lock in write-mode for that case only.
            if (existingComputer == nullptr) {
                m_ComputerManager->m_Lock.unlock();
                m_ComputerManager->m_Lock.lockForWrite();

                // Since we had to unlock to lock for write, someone could have raced and added
                // this PC before us. We have to check again whether it already exists.
                existingComputer = m_ComputerManager->m_KnownHosts.value(newComputer->uuid);
            }

            if (existingComputer != nullptr) {
                // Fold it into the existing PC
                bool changed = existingComputer->update(*newComputer);
                delete newComputer;

                // Drop the lock before notifying
                m_ComputerManager->m_Lock.unlock();

                // For non-mDNS clients, let them know it succeeded
                if (!m_Mdns) {
                    emit computerAddCompleted(true, false);
                }

                // Tell our client if something changed
                if (changed) {
                    qInfo() << existingComputer->name << "is now at" << existingComputer->activeAddress.toString();
                    emit computerStateChanged(existingComputer);
                }

                startLogin(existingComputer);
            }
            else {
                // Store this in our active sets
                m_ComputerManager->m_KnownHosts[newComputer->uuid] = newComputer;

                // Start polling if enabled (write lock required)
                m_ComputerManager->startPollingComputer(newComputer);

                // Drop the lock before notifying
                m_ComputerManager->m_Lock.unlock();

                // If this wasn't added via mDNS but it is a RFC 1918 IPv4 address and not a VPN,
                // go ahead and do the STUN request now to populate an external address.
                if (!m_Mdns && addressIsSiteLocalV4 && newComputer->getActiveAddressReachability() != NvComputer::RI_VPN) {
                    quint32 addr;
                    int err = LiFindExternalAddressIP4("stun.moonlight-stream.org", 3478, &addr);
                    if (err == 0) {
                        newComputer->setRemoteAddress(QHostAddress(qFromBigEndian(addr)));
                    }
                    else {
                        qWarning() << "STUN failed to get WAN address:" << err;
                    }
                }

                // For non-mDNS clients, let them know it succeeded
                if (!m_Mdns) {
                    emit computerAddCompleted(true, false);
                }

                // Tell our client about this new PC
                emit computerStateChanged(newComputer);

                startLogin(newComputer);
            }
        }
    }

    ComputerManager* m_ComputerManager;
    QString m_Name;
    NvAddress m_Address;
    NvAddress m_MdnsIpv6Address;
    QVector<NvAddress> m_FallbackAddresses;
    QString m_LoginUser;
    QString m_LoginPassword;
    bool m_Mdns;
    bool m_AboutToQuit;
};

void ComputerManager::addNewHost(NvAddress address, bool mdns, QString name, NvAddress mdnsIpv6Address,
                                 QVector<NvAddress> fallbackAddresses, QString loginUser, QString loginPassword)
{
    // Punt to a worker thread to avoid stalling the
    // UI while waiting for serverinfo query to complete
    PendingAddTask* addTask = new PendingAddTask(this, name, address, mdnsIpv6Address, mdns, fallbackAddresses,
                                                 loginUser, loginPassword);
    QThreadPool::globalInstance()->start(addTask);
}

#include "computermanager.moc"
