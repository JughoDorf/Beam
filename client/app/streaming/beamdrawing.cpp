#include "beamdrawing.h"
#include "backend/nvcomputer.h"
#include "backend/nvhttp.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QReadLocker>
#include <QDebug>
#include <QElapsedTimer>
#include <QEventLoop>

BeamDrawing::BeamDrawing(NvComputer* computer, const QString& channel) : m_Channel(channel)
{
    QReadLocker lock(&computer->lock);
    m_Address = computer->activeAddress; m_Port = computer->activeHttpsPort; m_Certificate = computer->serverCert;
    setObjectName("Beam Drawing");
}

BeamDrawing::~BeamDrawing() { stop(); }

void BeamDrawing::stop()
{
    { QMutexLocker lock(&m_Mutex); m_Stop = true; m_Pending.clear(); m_Wake.wakeAll(); }
    requestInterruption(); emit wakeup(); wait(); // Cancelable HTTP polls interruption at 20 ms, with a 1.5 s timeout.
}

bool BeamDrawing::enqueue(QJsonObject batch)
{
    QMutexLocker lock(&m_Mutex);
    if (m_Stop || m_Failed.load()) return false;
    if (batch.value("clear").toBool()) m_Pending.clear();
    if (!m_Pending.empty() && !batch.value("clear").toBool()) {
        auto &tail = m_Pending.back();
        auto points = tail.value("points").toArray(); const auto next = batch.value("points").toArray();
        if (tail.value("stroke") == batch.value("stroke") && points.size() + next.size() <= 32) {
            for (const auto &point : next) points.append(point);
            tail["points"] = points; m_Wake.wakeAll(); emit wakeup(); return true;
        }
    }
    if (m_Pending.size() >= 8) { m_Failed.store(true); return false; }
    m_Pending.push_back(std::move(batch)); m_Wake.wakeAll(); emit wakeup(); return true;
}

void BeamDrawing::run()
{
    QThread::currentThread()->setPriority(QThread::LowPriority);
    try {
        QNetworkAccessManager manager;
        QEventLoop idle;
        connect(this, &BeamDrawing::wakeup, &idle, &QEventLoop::quit, Qt::QueuedConnection);
        NvHTTP http(m_Address, m_Port, m_Certificate, true, &manager);
        http.setBeamChannel(m_Channel); http.setCancelableRequests(true);
        const auto hello = http.beamDrawing(); const auto epoch = NvHTTP::getXmlString(hello, "drawing_epoch");
        if (epoch.isEmpty() || epoch.size() > 128) throw GfeHttpResponseException(409, "No drawing session");
        while (!isInterruptionRequested()) {
            QJsonObject batch;
            {
                QMutexLocker lock(&m_Mutex);
                if (!m_Stop && m_Pending.empty() && !isInterruptionRequested()) {
                    lock.unlock();
                    // Socket closures and keep-alive expiry continue to run while no one draws.
                    idle.exec(QEventLoop::ExcludeUserInputEvents);
                    continue;
                }
                if (m_Stop || isInterruptionRequested()) break;
                // Coalesce high frequency pointer samples without a request per event.
                QElapsedTimer pause; pause.start();
                while (!m_Stop && pause.elapsed() < 35)
                    m_Wake.wait(&m_Mutex, static_cast<unsigned long>(qMax<qint64>(1, 35 - pause.elapsed())));
                if (m_Stop || m_Pending.empty()) break;
                batch = std::move(m_Pending.front()); m_Pending.pop_front();
            }
            batch["epoch"] = epoch;
            const auto body = QJsonDocument(batch).toJson(QJsonDocument::Compact);
            http.beamDrawing(&body);
        }
    } catch (const GfeHttpResponseException& e) {
        if (!isInterruptionRequested()) { qWarning() << "Beam drawing stopped:" << e.toQString(); m_Failed.store(true); }
    } catch (const QtNetworkReplyException& e) {
        if (!isInterruptionRequested()) { qWarning() << "Beam drawing stopped:" << e.toQString(); m_Failed.store(true); }
    }
}
