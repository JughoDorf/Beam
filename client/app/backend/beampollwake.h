#pragma once
#include <QMutex>
#include <QMutexLocker>
#include <QWaitCondition>

// Refreshes coalesce. Idle workers sleep once and stop wakes them immediately.
class BeamPollWake {
public:
    void refresh() { QMutexLocker lock(&m_Mutex); m_Refresh = true; m_Condition.wakeAll(); }
    void stop() { QMutexLocker lock(&m_Mutex); m_Stopped = true; m_Condition.wakeAll(); }
    bool takeRefresh() { QMutexLocker lock(&m_Mutex); const bool value = m_Refresh; m_Refresh = false; return value; }
    bool wait(unsigned long milliseconds) {
        QMutexLocker lock(&m_Mutex);
        if (!m_Stopped && !m_Refresh) m_Condition.wait(&m_Mutex, milliseconds);
        return !m_Stopped;
    }
private:
    QMutex m_Mutex;
    QWaitCondition m_Condition;
    bool m_Refresh = false, m_Stopped = false;
};
