#include "beamdiagnosticreport.h"
#include "beamversion.h"
#include "path.h"
#include "SDL_compat.h"
#include <QDateTime>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSemaphore>
#include <QStandardPaths>
#include <QThreadPool>
#include <QUuid>
#include <iterator>
#include <tuple>
#ifdef Q_OS_WIN32
#include <windows.h>
#include <psapi.h>
#endif

namespace {
// One worker for all windows; bounded queue, no new recurring timer/thread per stream.
QThreadPool& reportPool() {
    static QThreadPool pool;
    static const bool initialized = [] { pool.setMaxThreadCount(1); pool.setExpiryTimeout(5000); return true; }();
    Q_UNUSED(initialized);
    return pool;
}
QSemaphore& reportSlots() { static QSemaphore permits(16); return permits; }
QJsonArray flags(uint32_t bits) {
    QJsonArray result;
    const std::pair<uint32_t, const char*> names[] = {
        {BeamDiagnostics::NetworkFramesLost, "network_frames_lost"},
        {BeamDiagnostics::PacingFramesDropped, "pacing_frames_dropped"},
        {BeamDiagnostics::SlowDecode, "slow_decode"}, {BeamDiagnostics::LongQueue, "long_frame_queue"},
        {BeamDiagnostics::SlowHost, "host_processing_spike"}, {BeamDiagnostics::SlowRender, "slow_render"},
        {BeamDiagnostics::SlowEvent, "client_event_processing"},
        {BeamDiagnostics::FeedbackRetrying, "network_feedback_retrying"},
        {BeamDiagnostics::VideoStatisticsStale, "video_statistics_stale"}
    };
    for (const auto& name : names) if (bits & name.first) result.append(QString::fromLatin1(name.second));
    return result;
}
QJsonValue optional(bool present, double value) { return present ? QJsonValue(value) : QJsonValue(QJsonValue::Null); }
QJsonObject serializeSummary(const BeamDiagnostics::Summary& s) {
    const char* names[] = {"network_frames_lost", "pacing_frames_dropped", "slow_decode", "long_frame_queue",
        "host_processing_spike", "slow_render", "client_event_processing", "network_feedback_retrying", "video_statistics_stale"};
    static_assert(std::size(names) == std::tuple_size_v<decltype(s.flaggedWindows)>);
    QJsonObject flagged;
    for (size_t i = 0; i < s.flaggedWindows.size(); ++i) flagged.insert(QString::fromLatin1(names[i]), double(s.flaggedWindows[i]));
    return {{"elapsed_ms", double(s.elapsedMs)}, {"sample_count", double(s.samples)},
        {"observed_video_windows", double(s.videoWindows)}, {"unknown_video_windows", double(s.unknownWindows)},
        {"flagged_windows", flagged}, {"min_observed_rendered_fps", optional(s.hasFps, s.minRenderedFps)},
        {"max_observed_queue_mean_ms", optional(s.hasFps, s.maxQueueMeanMs)},
        {"max_video_age_ms", optional(s.hasAge, s.maxVideoAgeMs)}, {"peak_rtt_ms", optional(s.peakRttMs > 0, s.peakRttMs)},
        {"first_private_bytes", optional(s.hasMemory, double(s.firstPrivateBytes))},
        {"last_private_bytes", optional(s.hasMemory, double(s.lastPrivateBytes))},
        {"peak_private_bytes", optional(s.hasMemory, double(s.peakPrivateBytes))},
        {"peak_working_set_bytes", optional(s.hasMemory, double(s.peakWorkingSetBytes))},
        {"peak_cpu_one_core_percent", optional(s.hasCpu, s.peakCpu)},
        {"min_network_budget_kbps", optional(s.minBudgetKbps > 0, s.minBudgetKbps)},
        {"minimum_emergency_fps_limit", optional(s.minimumEmergencyFps > 0, s.minimumEmergencyFps)},
        {"last_known_policy_revision", optional(s.lastPolicyRevision > 0, s.lastPolicyRevision)}};
}
QJsonArray serializeSamples(const BeamDiagnostics::History& history, bool startup) {
    QJsonArray samples;
    for (size_t i = 0; i < (startup ? history.startupSize() : history.size()); ++i) {
        const auto& s = startup ? history.startupAt(i) : history.at(i);
        QJsonObject row{{"elapsed_ms", double(s.elapsedMs)}, {"max_event_processing_ms", int(s.maxEventMs)},
            {"flags", flags(s.flags)}, {"video_age_ms", optional(s.hasVideoAge, s.videoAgeMs)},
            {"client_cpu_one_core_percent", optional(s.resources.cpuAvailable, s.resources.cpuOneCorePercent)},
            {"client_private_bytes", optional(s.resources.memoryAvailable, double(s.resources.privateBytes))},
            {"client_working_set_bytes", optional(s.resources.memoryAvailable, double(s.resources.workingSetBytes))}};
        if (s.hasVideo) {
            const auto& v = s.video;
            row.insert("video", QJsonObject{{"window_ms", v.durationMs}, {"target_fps", int(v.targetFps)},
                {"received_fps", v.receivedFps}, {"decoded_fps", v.decodedFps}, {"rendered_fps", v.renderedFps},
                {"received_video_mbps", v.receivedVideoMbps},
                {"network_frame_drop_percent", v.networkDropPercent}, {"pacing_frame_drop_percent", v.pacingDropPercent},
                {"decode_mean_ms", optional(v.decodedFrames != 0, v.decodeMs)},
                {"frame_reassembly_mean_ms", optional(v.receivedFrames != 0, v.reassemblyMs)},
                {"frame_queue_mean_ms", optional(v.renderedFps > 0, v.queueMs)},
                {"render_mean_ms", optional(v.renderedFps > 0, v.renderMs)},
                {"host_mean_ms", optional(v.hostLatencyFrames != 0, v.hostMeanMs)},
                {"host_max_ms", optional(v.hostLatencyFrames != 0, v.hostMaxMs)},
                {"rtt_ms", optional(v.rttMs != 0, v.rttMs)}, {"rtt_variance_ms", optional(v.rttMs != 0, v.rttVarianceMs)},
                {"network_adaptation_requested", v.networkAdaptationRequested},
                {"network_adaptation_supported", v.networkAdaptationSupported < 0 ? QJsonValue(QJsonValue::Null) : QJsonValue(v.networkAdaptationSupported != 0)},
                {"network_adaptation_active", v.networkAdaptationActive},
                {"network_budget_kbps", optional(v.networkBudgetKbps > 0, v.networkBudgetKbps)},
                {"network_video_target_kbps", optional(v.networkVideoKbps > 0, v.networkVideoKbps)},
                {"network_frame_limit_fps", v.networkFrameLimitFps},
                {"network_feedback_retry_count", int(v.networkFeedbackRetryCount)},
                {"network_policy_revision", optional(v.networkPolicyRevision > 0, v.networkPolicyRevision)}});
        } else row.insert("video", QJsonValue(QJsonValue::Null));
        samples.append(row);
    }
    return samples;
}
QByteArray serialize(const BeamDiagnostics::History& history, const QJsonObject& metadata) {
    QJsonObject result = metadata;
    result.insert("samples", serializeSamples(history, false));
    result.insert("startup_samples", serializeSamples(history, true));
    result.insert("session_summary", serializeSummary(history.summary()));
    return QJsonDocument(result).toJson(QJsonDocument::Compact);
}
}

QString BeamDiagnosticReport::directory() {
    return Path::getDiagnosticDir();
}

void BeamDiagnosticReport::start(int width, int height, int fps, int bitrate, bool auxiliary) {
    m_Width = width; m_Height = height; m_Fps = fps; m_Bitrate = bitrate; m_Auxiliary = auxiliary;
    m_Id = QDateTime::currentDateTimeUtc().toString("yyyyMMdd-HHmmss-zzz") + "-" + QUuid::createUuid().toString(QUuid::Id128);
    m_Started = true;
    m_LastPoll = m_LastTick = SDL_GetTicks();
    resources(m_LastTick); // Prime CPU delta; no memory allocation or disk access.
}

void BeamDiagnosticReport::publish(const BeamDiagnostics::VideoWindow& window, uint32_t now) noexcept {
    std::unique_lock<std::mutex> lock(m_MailboxMutex, std::try_to_lock);
    if (!lock.owns_lock()) return; // Diagnostics must never hold up video submission.
    m_Window = window; m_PublishedAt = now; ++m_Sequence;
}

bool BeamDiagnosticReport::recentVideo(BeamDiagnostics::VideoWindow& window, uint32_t now) {
    std::unique_lock<std::mutex> lock(m_MailboxMutex, std::try_to_lock);
    if (!lock.owns_lock() || m_Sequence == 0 || uint32_t(now - m_PublishedAt) > 2500) return false;
    window = m_Window;
    return true;
}

void BeamDiagnosticReport::eventStarted(uint32_t now) { m_EventStart = now; m_InEvent = true; }

void BeamDiagnosticReport::eventFinished(uint32_t now) {
    if (m_InEvent) { m_MaxEventMs = (std::max)(m_MaxEventMs, uint32_t(now - m_EventStart)); m_InEvent = false; }
}

void BeamDiagnosticReport::poll(uint32_t now) {
    if (!m_Started) return;
    eventFinished(now);
    m_ElapsedMs += uint32_t(now - m_LastTick); m_LastTick = now;
    if (uint32_t(now - m_LastPoll) < 1000) return;
    // Preserve the clock phase: a 999 ms SDL wait must not repeatedly turn the
    // sampling interval into two seconds. Do not change the existing event wait.
    m_LastPoll += (uint32_t(now - m_LastPoll) / 1000) * 1000;
    BeamDiagnostics::Sample sample;
    sample.elapsedMs = m_ElapsedMs; sample.maxEventMs = m_MaxEventMs; m_MaxEventMs = 0;
    sample.resources = resources(now);
    {
        std::unique_lock<std::mutex> lock(m_MailboxMutex, std::try_to_lock);
        if (lock.owns_lock()) {
            sample.hasVideoAge = m_Sequence != 0;
            if (sample.hasVideoAge) sample.videoAgeMs = uint32_t(now - m_PublishedAt);
            if (m_Sequence != m_ConsumedSequence) {
                sample.hasVideo = true; sample.video = m_Window; m_ConsumedSequence = m_Sequence;
            }
        }
    }
    m_History.push(sample);
    if (m_History.automaticReportDue()) save("incident");
}

BeamDiagnostics::Resources BeamDiagnosticReport::resources(uint32_t now) {
    BeamDiagnostics::Resources result;
#ifdef Q_OS_WIN32
    FILETIME created{}, exited{}, kernel{}, user{};
    if (GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) {
        const uint64_t cpu = ((uint64_t(kernel.dwHighDateTime) << 32) | kernel.dwLowDateTime) +
                             ((uint64_t(user.dwHighDateTime) << 32) | user.dwLowDateTime);
        const uint32_t deltaMs = uint32_t(now - m_LastCpuTick);
        if (m_HaveCpu && deltaMs && cpu >= m_LastCpuTime) {
            result.cpuAvailable = true; result.cpuOneCorePercent = double(cpu - m_LastCpuTime) / deltaMs / 100.0;
        }
        m_HaveCpu = true; m_LastCpuTime = cpu; m_LastCpuTick = now;
    }
    PROCESS_MEMORY_COUNTERS_EX memory{}; memory.cb = sizeof(memory);
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory))) {
        result.memoryAvailable = true; result.privateBytes = memory.PrivateUsage; result.workingSetBytes = memory.WorkingSetSize;
    }
#else
    Q_UNUSED(now);
#endif
    return result;
}

bool BeamDiagnosticReport::save(const QString& reason) {
    const QString folder = m_OutputDirectory.isEmpty() ? directory() : m_OutputDirectory;
    if ((reason != "incident" && reason != "manual" && reason != "finished") ||
        !m_Started || !m_History.size() || folder.isEmpty() || !reportSlots().tryAcquire()) return false;
    const auto history = m_History; // Fixed-size copy; JSON and file work stay off the SDL thread.
    const QString suffix = reason == "incident" ? QString("incident-%1").arg(history.automaticReports()) : reason;
    const QString name = "beam-session-" + m_Id + "-" + suffix + ".json";
    const QJsonObject metadata{{"schema", 3}, {"client_version", BEAM_VERSION_STR}, {"reason", reason},
        {"network_feedback_revision", 7},
        {"diagnostic_revision", 2},
        {"recorded_at_utc", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
        {"requested_width", m_Width}, {"requested_height", m_Height}, {"requested_fps", m_Fps},
        {"requested_bitrate_kbps", m_Bitrate}, {"auxiliary_window", m_Auxiliary},
        {"history_limit_ms", double(BeamDiagnostics::History::RetentionMs)},
        {"startup_limit_ms", double(BeamDiagnostics::History::StartupMs)},
        {"interpretation", "Interval averages, not per-frame percentiles. Flags are clues, not a proven cause. Low FPS on static content is not flagged. CPU is percent of one logical core; video frame losses are not packet losses. No GPU or server resource measurements."}};
    reportPool().start([history, metadata, folder, name] {
        const QByteArray data = serialize(history, metadata);
        bool saved = false;
        if (data.size() <= 256 * 1024 && QDir().mkpath(folder)) {
            QSaveFile file(QDir(folder).filePath(name));
            file.setDirectWriteFallback(false);
            if (file.open(QIODevice::WriteOnly)) saved = file.write(data) == data.size() && file.commit();
        }
        if (saved) {
            // UTC timestamp prefixes sort oldest first. Never touch unrelated files.
            QDir dir(folder);
            const auto files = dir.entryList({"beam-session-*.json"}, QDir::Files, QDir::Name);
            for (qsizetype i = 0; i < files.size() - 12; ++i) dir.remove(files[i]);
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Beam: diagnostic report saved: %s", QDir(folder).filePath(name).toUtf8().constData());
        } else SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "Beam: unable to save diagnostic report");
        reportSlots().release();
    });
    return true;
}
