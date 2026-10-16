#include "backend/computermanager.h"
#include "streaming/session.h"

#include <QAbstractListModel>

class ComputerModel : public QAbstractListModel
{
    Q_OBJECT

    enum Roles
    {
        NameRole = Qt::UserRole,
        OnlineRole,
        PairedRole,
        BusyRole,
        WakeableRole,
        StatusUnknownRole,
        ServerSupportedRole,
        DetailsRole,
        BeamServerRole,
        BeamUserRole,
        BeamControlRole,
        BeamGamepadRole,
        BeamAddressRole,
        BeamPingRole,
        BeamPreviewRole,
        BeamScreenCountRole,
        BeamTargetRole,
        BeamMainAppRole  // Beam: the screen "Подключиться" opens
    };

public:
    explicit ComputerModel(QObject* object = nullptr);

    // Must be called before any QAbstractListModel functions
    Q_INVOKABLE void initialize(ComputerManager* computerManager);

    QVariant data(const QModelIndex &index, int role) const override;

    int rowCount(const QModelIndex &parent) const override;

    virtual QHash<int, QByteArray> roleNames() const override;

    Q_INVOKABLE void deleteComputer(int computerIndex);

    Q_INVOKABLE void loginComputer(int computerIndex, QString user, QString password);

    Q_INVOKABLE void logoutComputer(int computerIndex);

    Q_INVOKABLE QString computerName(int computerIndex);

    Q_INVOKABLE void testConnectionForComputer(int computerIndex);

    Q_INVOKABLE void wakeComputer(int computerIndex);

    Q_INVOKABLE void renameComputer(int computerIndex, QString name);

    Q_INVOKABLE Session* createSessionForCurrentGame(int computerIndex);

    // Beam: stream a screen straight from the server list ("Подключиться")
    Q_INVOKABLE Session* createBeamSession(int computerIndex, int appId);

    // Beam: what the screen is ({name, number, virtual, width, height}), empty if gone
    Q_INVOKABLE QVariantMap beamAppInfo(int computerIndex, int appId);

    // Beam: note the screen streamed from this server now (see BeamRecent)
    Q_INVOKABLE void beamRememberLaunch(int computerIndex, int appId);

signals:
    void pairingCompleted(QVariant error, int computerIndex);
    void connectionTestCompleted(int result, QString blockedPorts);

private slots:
    void handleComputerStateChanged(NvComputer* computer);

    void handleComputerPingChanged(NvComputer* computer);

    void handlePairingCompleted(NvComputer* computer, QString error);

private:
    QVector<NvComputer*> m_Computers;
    ComputerManager* m_ComputerManager;
};
