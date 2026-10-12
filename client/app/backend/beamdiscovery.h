#pragma once
#include <QObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QSet>
#include <QVariantList>
#include <QQueue>
#include <QHostAddress>

inline constexpr char BeamDiscoveryService[] = "_nvstream._tcp.local.";
inline constexpr char BeamLegacyDiscoveryService[] = "_beam._tcp.local.";

/** Bounded, user-started unicast discovery for networks without multicast. */
class BeamDiscovery : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(int completed READ completed NOTIFY changed)
    Q_PROPERTY(int total READ total NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)
    Q_PROPERTY(QVariantList results READ results NOTIFY changed)
public:
    explicit BeamDiscovery(QObject* parent = nullptr);
    bool busy() const { return m_Busy; }
    int completed() const { return m_Completed; }
    int total() const { return m_Total; }
    QString error() const { return m_Error; }
    QVariantList results() const { return m_Results; }
    Q_INVOKABLE void start(const QString& targets, int port = 49000);
    void startLocal(const QStringList& targets);
    Q_INVOKABLE void cancel();
    Q_INVOKABLE QStringList networks() const;
    QStringList localTargets() const;
    static QString localTarget(const QHostAddress& address, int prefix);
    static QStringList expandTargets(const QString& targets, QString& error);
signals:
    void changed();
    void found(const QString& name, const QHostAddress& address, quint16 port);
    void finished();
private:
    void startSearch(const QString& targets, int port, int concurrency, int timeout);
    void pump();
    QNetworkAccessManager m_Network;
    QQueue<QUrl> m_Queue;
    QSet<QNetworkReply*> m_Active;
    QVariantList m_Results;
    QString m_Error;
    bool m_Busy = false;
    int m_Completed = 0, m_Total = 0;
    int m_Concurrency = 16, m_RequestTimeout = 2000;
};
