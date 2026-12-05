#pragma once

#include "beamdiagnostics.h"
#include <QString>
#include <mutex>

/** One latest-window mailbox and a bounded history per video session. The decoder
 * only publishes once a second with try_lock; disk work runs on a separate worker. */
class BeamDiagnosticReport {
public:
    explicit BeamDiagnosticReport(QString outputDirectory = {}) : m_OutputDirectory(std::move(outputDirectory)) {}
    void start(int width, int height, int fps, int bitrate, bool auxiliary);
    void publish(const BeamDiagnostics::VideoWindow& window, uint32_t now) noexcept;
    bool recentVideo(BeamDiagnostics::VideoWindow& window, uint32_t now);
    void poll(uint32_t now);
    void eventStarted(uint32_t now);
    void eventFinished(uint32_t now);
    bool save(const QString& reason);
    static QString directory();
private:
    BeamDiagnostics::Resources resources(uint32_t now);
    std::mutex m_MailboxMutex;
    BeamDiagnostics::VideoWindow m_Window;
    uint32_t m_PublishedAt = 0;
    uint64_t m_Sequence = 0, m_ConsumedSequence = 0;
    BeamDiagnostics::History m_History;
    uint32_t m_LastPoll = 0, m_LastTick = 0, m_EventStart = 0, m_MaxEventMs = 0;
    uint64_t m_ElapsedMs = 0, m_LastCpuTime = 0;
    uint32_t m_LastCpuTick = 0;
    bool m_Started = false, m_InEvent = false, m_HaveCpu = false;
    int m_Width = 0, m_Height = 0, m_Fps = 0, m_Bitrate = 0;
    bool m_Auxiliary = false;
    QString m_Id;
    QString m_OutputDirectory;
};
