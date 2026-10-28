#pragma once

#include <QThread>
#include <QMutex>
#include <QWaitCondition>
#include <QJsonObject>
#include <QSslCertificate>
#include <atomic>
#include <deque>
#include "backend/nvaddress.h"

class NvComputer;

// One bounded worker per drawing window. No network request on the SDL thread.
class BeamDrawing : public QThread
{
    Q_OBJECT
public:
    BeamDrawing(NvComputer* computer, const QString& channel);
    ~BeamDrawing() override;
    bool enqueue(QJsonObject batch);
    bool failed() const { return m_Failed.load(); }
    void stop();
signals:
    void wakeup();
private:
    void run() override;
    NvAddress m_Address;
    uint16_t m_Port;
    QSslCertificate m_Certificate;
    QString m_Channel;
    QMutex m_Mutex;
    QWaitCondition m_Wake;
    std::deque<QJsonObject> m_Pending;
    bool m_Stop = false;
    std::atomic<bool> m_Failed {false};
};
