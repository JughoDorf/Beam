#include "computermodel.h"
#include "backend/beamrecent.h"

#include <QThreadPool>

ComputerModel::ComputerModel(QObject* object)
    : QAbstractListModel(object) {}

void ComputerModel::initialize(ComputerManager* computerManager)
{
    m_ComputerManager = computerManager;
    connect(m_ComputerManager, &ComputerManager::computerStateChanged,
            this, &ComputerModel::handleComputerStateChanged);
    connect(m_ComputerManager, &ComputerManager::computerPingChanged,
            this, &ComputerModel::handleComputerPingChanged);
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
        return computer->isBeamServer && computer->beamActiveSessions >= 0 ? computer->beamActiveSessions > 0 : computer->currentGameId != 0;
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
    case BeamGamepadRole:
        return computer->beamGamepad;
    case BeamAddressRole:
        // Beam: shown on the server card; the manual address the user typed wins
        if (!computer->manualAddress.isNull()) {
            return computer->manualAddress.address();
        }
        return computer->activeAddress.isNull() ? computer->localAddress.address() : computer->activeAddress.address();
    case BeamPingRole:
        return computer->state == NvComputer::CS_ONLINE ? computer->beamPingMs : -1;
    case BeamPreviewRole:
        return computer->state == NvComputer::CS_ONLINE && computer->pairState == NvComputer::PS_PAIRED ? computer->beamPreview : QString();
    case BeamScreenCountRole: {
        int count = 0;
        for (const auto& app : computer->appList) if (!app.hidden && !app.beamVirtual) count++;
        return count;
    }
    case BeamTargetRole:
    case BeamMainAppRole: {
        const auto result = [&](int id) -> QVariant {
            if (role == BeamMainAppRole) return id;
            QVariantMap info;
            for (const auto& app : computer->appList) if (app.id == id) {
                info["name"] = app.name; info["refresh"] = app.beamRefresh;
                info["virtual"] = app.beamVirtual;
            }
            return info;
        };
        // The screen streamed from here last, else the primary one, else the first
        const int last = BeamRecent::appId(computer->uuid);
        int primary = 0, first = 0;
        for (const NvApp& app : computer->appList) {
            if (app.hidden) {
                continue;
            }
            if (app.id == last) {
                return result(last);
            }
            if (app.beamVirtual) {
                continue;
            }
            if (first == 0) {
                first = app.id;
            }
            if (app.beamPrimary && primary == 0) {
                primary = app.id;
            }
        }
        return result(primary != 0 ? primary : first);
    }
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

        const QString beamVersion = computer->beamVersion.isEmpty()
            ? QString() : tr("Версия Beam Server: %1").arg(computer->beamVersion) + '\n';
        return tr("Name: %1").arg(computer->name) + '\n' + beamVersion +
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
    names[BeamGamepadRole] = "beamGamepad";
    names[BeamAddressRole] = "address";
    names[BeamMainAppRole] = "beamMainApp";
    names[BeamPingRole] = "beamPingMs";
    names[BeamPreviewRole] = "beamPreview";
    names[BeamScreenCountRole] = "beamScreenCount";
    names[BeamTargetRole] = "beamTarget";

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
    emit dataChanged(createIndex(computerIndex, 0), createIndex(computerIndex, 0), {BeamMainAppRole});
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
        if (index >= 0) emit dataChanged(createIndex(index, 0), createIndex(index, 0));
    }
}

void ComputerModel::handleComputerPingChanged(NvComputer* computer)
{
    // Only the ping label depends on this role; the card and host list stay as they are
    int index = m_Computers.indexOf(computer);
    if (index >= 0) emit dataChanged(createIndex(index, 0), createIndex(index, 0), {BeamPingRole});
}

#include "computermodel.moc"
