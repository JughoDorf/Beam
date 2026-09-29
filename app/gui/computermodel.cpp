#include "computermodel.h"
#include "backend/beamrecent.h"

#include <QThreadPool>
#include <QUrl>

ComputerModel::ComputerModel(QObject* object)
    : QAbstractListModel(object) {}

void ComputerModel::initialize(ComputerManager* computerManager)
{
    m_ComputerManager = computerManager;
    connect(m_ComputerManager, &ComputerManager::computerStateChanged,
            this, &ComputerModel::handleComputerStateChanged);
    connect(m_ComputerManager, &ComputerManager::pairingCompleted,
            this, &ComputerModel::handlePairingCompleted);

    m_Computers = m_ComputerManager->getComputers();
}

QVariant ComputerModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid()) {
        return QVariant();
    }

    Q_ASSERT(index.row() < m_Computers.count());

    NvComputer* computer = m_Computers[index.row()];
    QReadLocker lock(&computer->lock);

    switch (role) {
    case NameRole:
        return computer->name;
    case OnlineRole:
        return computer->state == NvComputer::CS_ONLINE;
    case PairedRole:
        return computer->pairState == NvComputer::PS_PAIRED;
    case BusyRole:
        return computer->currentGameId != 0;
    case WakeableRole:
        return !computer->macAddress.isEmpty();
    case StatusUnknownRole:
        return computer->state == NvComputer::CS_UNKNOWN;
    case ServerSupportedRole:
        return computer->isSupportedServerVersion;
    case BeamServerRole:
        return computer->isBeamServer;
    case BeamUserRole:
        return computer->beamUser;
    case BeamControlRole:
        return computer->beamControl;
    case BeamAddressRole:
        // Beam: shown on the server card; the manual address the user typed wins
        if (!computer->manualAddress.isNull()) {
            return computer->manualAddress.address();
        }
        return computer->activeAddress.isNull() ? computer->localAddress.address() : computer->activeAddress.address();
    case BeamStreamingRole:
        return computer->beamStreaming;
    case BeamPingRole:
        return computer->beamPingMs;
    case BeamLinkRole:
        return computer->beamLink;
    case BeamSnapshotRole:
        // The version makes the image reload when a fresh picture replaces the file
        return computer->beamSnapshot.isEmpty() ? QString()
                                                : QUrl::fromLocalFile(computer->beamSnapshot).toString() + "?v=" + QString::number(computer->beamSnapshotVersion);
    case BeamDisplaysRole: {
        // Numbered screens in order, then "all screens", then the virtual screen
        QVector<const NvApp*> apps;
        for (const NvApp& app : computer->appList) {
            if (!app.hidden) {
                apps.append(&app);
            }
        }
        std::stable_sort(apps.begin(), apps.end(), [](const NvApp* a, const NvApp* b) {
            auto rank = [](const NvApp* app) { return app->beamVirtual ? 2 : app->beamAll ? 1 : 0; };
            return rank(a) != rank(b) ? rank(a) < rank(b) : a->beamNumber < b->beamNumber;
        });
        QVariantList displays;
        for (const NvApp* app : apps) {
            QVariantMap display;
            display["appid"] = app->id;
            display["number"] = app->beamNumber;
            display["all"] = app->beamAll;
            display["virtual"] = app->beamVirtual;
            display["primary"] = app->beamPrimary;
            display["name"] = app->name;
            displays.append(display);
        }
        return displays;
    }
    case BeamLastAppRole:
        return BeamRecent::appId(computer->uuid);
    case DetailsRole: {
        QString state, pairState;

        switch (computer->state) {
        case NvComputer::CS_ONLINE:
            state = tr("Online");
            break;
        case NvComputer::CS_OFFLINE:
            state = tr("Offline");
            break;
        default:
            state = tr("Unknown");
            break;
        }

        switch (computer->pairState) {
        case NvComputer::PS_PAIRED:
            pairState = computer->beamUser.isEmpty() ? tr("Вход выполнен") : tr("Вход выполнен: %1").arg(computer->beamUser);
            break;
        case NvComputer::PS_NOT_PAIRED:
            pairState = tr("Вход не выполнен");
            break;
        default:
            pairState = tr("Unknown");
            break;
        }

        return tr("Name: %1").arg(computer->name) + '\n' +
               tr("Status: %1").arg(state) + '\n' +
               tr("Active Address: %1").arg(computer->activeAddress.toString()) + '\n' +
               tr("UUID: %1").arg(computer->uuid) + '\n' +
               tr("Local Address: %1").arg(computer->localAddress.toString()) + '\n' +
               tr("Remote Address: %1").arg(computer->remoteAddress.toString()) + '\n' +
               tr("IPv6 Address: %1").arg(computer->ipv6Address.toString()) + '\n' +
               tr("Manual Address: %1").arg(computer->manualAddress.toString()) + '\n' +
               tr("MAC Address: %1").arg(computer->macAddress.isEmpty() ? tr("Unknown") : QString(computer->macAddress.toHex(':'))) + '\n' +
               tr("Pair State: %1").arg(pairState) + '\n' +
               tr("Running Game ID: %1").arg(computer->state == NvComputer::CS_ONLINE ? QString::number(computer->currentGameId) : tr("Unknown")) + '\n' +
               tr("HTTPS Port: %1").arg(computer->state == NvComputer::CS_ONLINE ? QString::number(computer->activeHttpsPort) : tr("Unknown"));
    }
    default:
        return QVariant();
    }
}

int ComputerModel::rowCount(const QModelIndex& parent) const
{
    // We should not return a count for valid index values,
    // only the parent (which will not have a "valid" index).
    if (parent.isValid()) {
        return 0;
    }

    return m_Computers.count();
}

QHash<int, QByteArray> ComputerModel::roleNames() const
{
    QHash<int, QByteArray> names;

    names[NameRole] = "name";
    names[OnlineRole] = "online";
    names[PairedRole] = "paired";
    names[BusyRole] = "busy";
    names[WakeableRole] = "wakeable";
    names[StatusUnknownRole] = "statusUnknown";
    names[ServerSupportedRole] = "serverSupported";
    names[DetailsRole] = "details";
    names[BeamServerRole] = "beamServer";
    names[BeamUserRole] = "beamUser";
    names[BeamControlRole] = "beamControl";
    names[BeamAddressRole] = "address";
    names[BeamStreamingRole] = "beamStreaming";
    names[BeamPingRole] = "beamPing";
    names[BeamLinkRole] = "beamLink";
    names[BeamSnapshotRole] = "beamSnapshot";
    names[BeamDisplaysRole] = "beamDisplays";
    names[BeamLastAppRole] = "beamLastApp";

    return names;
}

Session* ComputerModel::createBeamSession(int computerIndex, int appId)
{
    if (computerIndex < 0 || computerIndex >= m_Computers.count()) {
        return nullptr;
    }
    NvComputer* computer = m_Computers[computerIndex];
    NvApp target;
    {
        QReadLocker lock(&computer->lock);
        for (const NvApp& app : computer->appList) {
            if (app.id == appId) {
                target = app;
            }
        }
    }
    return target.id == appId && appId != 0 ? new Session(computer, target) : nullptr;
}

QVariantMap ComputerModel::beamAppInfo(int computerIndex, int appId)
{
    QVariantMap info;
    if (computerIndex < 0 || computerIndex >= m_Computers.count()) {
        return info;
    }
    NvComputer* computer = m_Computers[computerIndex];
    QReadLocker lock(&computer->lock);
    for (const NvApp& app : computer->appList) {
        if (app.id == appId) {
            info["name"] = app.name;
            info["number"] = app.beamNumber;
            info["all"] = app.beamAll;
            info["virtual"] = app.beamVirtual;
            info["width"] = app.beamWidth;
            info["height"] = app.beamHeight;
        }
    }
    return info;
}

void ComputerModel::beamRememberLaunch(int computerIndex, int appId)
{
    if (computerIndex < 0 || computerIndex >= m_Computers.count()) {
        return;
    }
    QString uuid;
    {
        QReadLocker lock(&m_Computers[computerIndex]->lock);
        uuid = m_Computers[computerIndex]->uuid;
    }
    BeamRecent::remember(uuid, appId);
    emit dataChanged(createIndex(computerIndex, 0), createIndex(computerIndex, 0), {BeamLastAppRole});
}

QVariantMap ComputerModel::beamRecent()
{
    QVariantMap recent;
    qint64 latest = 0;
    for (int i = 0; i < m_Computers.count(); i++) {
        QString uuid;
        {
            QReadLocker lock(&m_Computers[i]->lock);
            uuid = m_Computers[i]->uuid;
        }
        const qint64 time = BeamRecent::time(uuid);
        if (time > latest) {
            latest = time;
            recent["index"] = i;
            recent["appid"] = BeamRecent::appId(uuid);
            recent["time"] = time;
        }
    }
    if (recent.isEmpty()) {
        return recent;
    }

    // What the banner shows about that server
    const QModelIndex row = createIndex(recent["index"].toInt(), 0);
    for (int role : {NameRole, OnlineRole, PairedRole, BeamServerRole, BeamSnapshotRole, BeamLinkRole, BeamPingRole, BeamStreamingRole}) {
        recent[QString::fromLatin1(roleNames().value(role))] = data(row, role);
    }
    const QVariantMap info = beamAppInfo(recent["index"].toInt(), recent["appid"].toInt());
    recent["found"] = !info.isEmpty();
    recent["title"] = info.isEmpty() ? QString()
                    : info["all"].toBool() ? tr("Все экраны")
                    : info["virtual"].toBool() ? tr("Виртуальный экран")
                    : info["number"].toInt() > 0 ? tr("Экран %1").arg(info["number"].toInt())
                    : info["name"].toString();
    return recent;
}

Session* ComputerModel::createSessionForCurrentGame(int computerIndex)
{
    Q_ASSERT(computerIndex < m_Computers.count());

    NvComputer* computer = m_Computers[computerIndex];

    // We must currently be streaming a game to use this function
    Q_ASSERT(computer->currentGameId != 0);

    for (NvApp& app : computer->appList) {
        if (app.id == computer->currentGameId) {
            return new Session(computer, app);
        }
    }

    // We have a current running app but it's not in our app list
    Q_ASSERT(false);
    return nullptr;
}

void ComputerModel::deleteComputer(int computerIndex)
{
    Q_ASSERT(computerIndex < m_Computers.count());

    beginRemoveRows(QModelIndex(), computerIndex, computerIndex);

    // m_Computer[computerIndex] will be deleted by this call
    m_ComputerManager->deleteHost(m_Computers[computerIndex]);

    // Remove the now invalid item
    m_Computers.removeAt(computerIndex);

    endRemoveRows();
}

class DeferredWakeHostTask : public QRunnable
{
public:
    DeferredWakeHostTask(NvComputer* computer)
        : m_Computer(computer) {}

    void run()
    {
        m_Computer->wake();
    }

private:
    NvComputer* m_Computer;
};

void ComputerModel::wakeComputer(int computerIndex)
{
    Q_ASSERT(computerIndex < m_Computers.count());

    DeferredWakeHostTask* wakeTask = new DeferredWakeHostTask(m_Computers[computerIndex]);
    QThreadPool::globalInstance()->start(wakeTask);
}

void ComputerModel::renameComputer(int computerIndex, QString name)
{
    Q_ASSERT(computerIndex < m_Computers.count());

    m_ComputerManager->renameHost(m_Computers[computerIndex], name);
}

class DeferredTestConnectionTask : public QObject, public QRunnable
{
    Q_OBJECT
public:
    void run()
    {
        unsigned int portTestResult = LiTestClientConnectivity("qt.conntest.moonlight-stream.org", 443, ML_PORT_FLAG_ALL);
        if (portTestResult == ML_TEST_RESULT_INCONCLUSIVE) {
            emit connectionTestCompleted(-1, QString());
        }
        else {
            char blockedPorts[512];
            LiStringifyPortFlags(portTestResult, "\n", blockedPorts, sizeof(blockedPorts));
            emit connectionTestCompleted(portTestResult, QString(blockedPorts));
        }
    }

signals:
    void connectionTestCompleted(int result, QString blockedPorts);
};

void ComputerModel::testConnectionForComputer(int)
{
    DeferredTestConnectionTask* testConnectionTask = new DeferredTestConnectionTask();
    QObject::connect(testConnectionTask, &DeferredTestConnectionTask::connectionTestCompleted,
                     this, &ComputerModel::connectionTestCompleted);
    QThreadPool::globalInstance()->start(testConnectionTask);
}

void ComputerModel::loginComputer(int computerIndex, QString user, QString password)
{
    Q_ASSERT(computerIndex < m_Computers.count());

    m_ComputerManager->pairHost(m_Computers[computerIndex], user, password);
}

void ComputerModel::logoutComputer(int computerIndex)
{
    Q_ASSERT(computerIndex < m_Computers.count());

    m_ComputerManager->logoutHost(m_Computers[computerIndex]);
}

void ComputerModel::handlePairingCompleted(NvComputer* computer, QString error)
{
    emit pairingCompleted(error.isEmpty() ? QVariant() : error, m_Computers.indexOf(computer));
}

QString ComputerModel::computerName(int computerIndex)
{
    if (computerIndex < 0 || computerIndex >= m_Computers.count()) {
        return QString();
    }

    QReadLocker lock(&m_Computers[computerIndex]->lock);
    return m_Computers[computerIndex]->name;
}

void ComputerModel::handleComputerStateChanged(NvComputer* computer)
{
    QVector<NvComputer*> newComputerList = m_ComputerManager->getComputers();

    // Reset the model if the structural layout of the list has changed
    if (m_Computers != newComputerList) {
        beginResetModel();
        m_Computers = newComputerList;
        endResetModel();
    }
    else {
        // Let the view know that this specific computer changed
        int index = m_Computers.indexOf(computer);
        emit dataChanged(createIndex(index, 0), createIndex(index, 0));
    }
}

#include "computermodel.moc"
