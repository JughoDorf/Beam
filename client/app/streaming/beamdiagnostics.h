#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

/** Read-only interval diagnostics. Low FPS alone is not a fault: a static desktop
 * may supply very few frames. Percentages describe video frames, not UDP packets. */
namespace BeamDiagnostics {
struct VideoWindow {
    double durationMs = 0;
    double receivedFps = 0, decodedFps = 0, renderedFps = 0;
    double networkDropPercent = 0, pacingDropPercent = 0;
    double decodeMs = 0, queueMs = 0, renderMs = 0, reassemblyMs = 0;
    double hostMeanMs = 0, hostMaxMs = 0;
    double receivedVideoMbps = 0;
    uint32_t targetFps = 0, receivedFrames = 0, decodedFrames = 0, renderedFrames = 0, hostLatencyFrames = 0;
    uint32_t rttMs = 0, rttVarianceMs = 0;
    bool networkAdaptationRequested = false, networkAdaptationActive = false;
    int networkAdaptationSupported = -1, networkBudgetKbps = 0, networkVideoKbps = 0, networkFrameLimitFps = 0;
    unsigned networkFeedbackRetryCount = 0;
    int networkPolicyRevision = 0;
};
struct Resources {
    bool cpuAvailable = false, memoryAvailable = false;
    double cpuOneCorePercent = 0;
    uint64_t privateBytes = 0, workingSetBytes = 0;
};
enum Flag : uint32_t {
    NetworkFramesLost = 1, PacingFramesDropped = 2, SlowDecode = 4,
    LongQueue = 8, SlowHost = 16, SlowRender = 32, SlowEvent = 64, FeedbackRetrying = 128,
    VideoStatisticsStale = 256
};
struct Sample {
    uint64_t elapsedMs = 0;
    uint32_t videoAgeMs = 0, maxEventMs = 0, flags = 0;
    bool hasVideo = false, hasVideoAge = false;
    VideoWindow video;
    Resources resources;
};

/** Fixed-size whole-session counters. These summarize observed windows, not
 * every frame; missing observations remain explicit rather than fabricated. */
struct Summary {
    uint64_t elapsedMs = 0, samples = 0, videoWindows = 0, unknownWindows = 0;
    std::array<uint64_t, 9> flaggedWindows {};
    bool hasMemory = false, hasCpu = false, hasFps = false, hasAge = false;
    uint64_t firstPrivateBytes = 0, lastPrivateBytes = 0, peakPrivateBytes = 0, peakWorkingSetBytes = 0;
    double peakCpu = 0, minRenderedFps = 0, maxQueueMeanMs = 0;
    uint32_t peakRttMs = 0, maxVideoAgeMs = 0;
    int minBudgetKbps = 0, minimumEmergencyFps = 0, lastPolicyRevision = 0;
    void observe(const Sample& s) {
        ++samples; elapsedMs = s.elapsedMs;
        for (size_t i = 0; i < flaggedWindows.size(); ++i)
            if (s.flags & (1u << i)) ++flaggedWindows[i];
        if (s.resources.memoryAvailable) {
            if (!hasMemory) firstPrivateBytes = s.resources.privateBytes;
            hasMemory = true; lastPrivateBytes = s.resources.privateBytes;
            peakPrivateBytes = (std::max)(peakPrivateBytes, s.resources.privateBytes);
            peakWorkingSetBytes = (std::max)(peakWorkingSetBytes, s.resources.workingSetBytes);
        }
        if (s.resources.cpuAvailable) { hasCpu = true; peakCpu = (std::max)(peakCpu, s.resources.cpuOneCorePercent); }
        if (s.hasVideoAge) { hasAge = true; maxVideoAgeMs = (std::max)(maxVideoAgeMs, s.videoAgeMs); }
        if (!s.hasVideo || s.video.durationMs <= 0) { ++unknownWindows; return; }
        ++videoWindows;
        const auto& v = s.video;
        minRenderedFps = hasFps ? (std::min)(minRenderedFps, v.renderedFps) : v.renderedFps;
        hasFps = true; maxQueueMeanMs = (std::max)(maxQueueMeanMs, v.queueMs);
        peakRttMs = (std::max)(peakRttMs, v.rttMs);
        if (v.networkBudgetKbps > 0) minBudgetKbps = minBudgetKbps ? (std::min)(minBudgetKbps, v.networkBudgetKbps) : v.networkBudgetKbps;
        if (v.networkFrameLimitFps > 0) minimumEmergencyFps = minimumEmergencyFps ? (std::min)(minimumEmergencyFps, v.networkFrameLimitFps) : v.networkFrameLimitFps;
        if (v.networkPolicyRevision > 0) lastPolicyRevision = v.networkPolicyRevision;
    }
};

class History {
public:
    static constexpr size_t Capacity = 120;
    static constexpr uint64_t RetentionMs = 120000;
    static constexpr size_t StartupCapacity = 30;
    static constexpr uint64_t StartupMs = 30000;
    static constexpr unsigned MaxAutomaticReports = 6;

    void push(Sample sample) {
        while (m_Count && sample.elapsedMs - at(0).elapsedMs > RetentionMs) {
            m_First = (m_First + 1) % Capacity; --m_Count;
        }
        sample.flags = classify(sample);
        m_Summary.observe(sample);
        if (sample.elapsedMs <= StartupMs && m_StartupCount < StartupCapacity)
            m_Startup[m_StartupCount++] = sample;
        if (m_Count == Capacity) { m_First = (m_First + 1) % Capacity; --m_Count; }
        m_Samples[(m_First + m_Count++) % Capacity] = sample;
    }
    size_t size() const { return m_Count; }
    const Sample& at(size_t index) const { return m_Samples[(m_First + index) % Capacity]; }
    size_t startupSize() const { return m_StartupCount; }
    const Sample& startupAt(size_t index) const { return m_Startup[index]; }
    const Summary& summary() const { return m_Summary; }

    /** Capture at most six automatic incidents, at least 30 seconds apart.
     * Five seconds of startup are excluded; manual/final reports remain available. */
    bool automaticReportDue() {
        if (!m_Count) return false;
        const auto& last = at(m_Count - 1);
        if (!last.flags || last.elapsedMs < 5000 || m_AutomaticReports >= MaxAutomaticReports ||
            (m_AutomaticReports && last.elapsedMs - m_LastReportMs < 30000)) return false;
        ++m_AutomaticReports; m_LastReportMs = last.elapsedMs; return true;
    }
    unsigned automaticReports() const { return m_AutomaticReports; }

    static uint32_t classify(const Sample& s) {
        uint32_t flags = s.maxEventMs >= 100 ? SlowEvent : 0;
        // A frozen decode path may publish no new window at all. Keep video
        // unknown (never fabricate 0 FPS/loss), but retain an automatic incident
        // after a previously observed stream stops publishing for five seconds.
        // This is a missing-observation hint, not a diagnosis of network loss.
        if (!s.hasVideo && s.hasVideoAge && s.elapsedMs >= 10000 && s.videoAgeMs >= 5000)
            flags |= VideoStatisticsStale;
        if (!s.hasVideo) return flags;
        const auto& v = s.video;
        if (v.networkAdaptationRequested && v.networkAdaptationSupported == 1 &&
            !v.networkAdaptationActive && v.networkFeedbackRetryCount >= 3) flags |= FeedbackRetrying;
        if (v.networkDropPercent >= 2) flags |= NetworkFramesLost;
        if (v.pacingDropPercent >= 2) flags |= PacingFramesDropped;
        if (!v.targetFps) return flags;
        const double budgetMs = 1000.0 / v.targetFps;
        if (v.decodedFrames >= 10 && v.decodeMs > budgetMs) flags |= SlowDecode;
        if (v.queueMs > 50) flags |= LongQueue;
        if (v.hostLatencyFrames >= 5 && v.hostMaxMs > (std::max)(50.0, 4 * budgetMs)) flags |= SlowHost;
        if (v.renderMs > (std::max)(35.0, 2 * budgetMs)) flags |= SlowRender;
        return flags;
    }
private:
    std::array<Sample, Capacity> m_Samples{};
    std::array<Sample, StartupCapacity> m_Startup{};
    size_t m_StartupCount = 0;
    size_t m_First = 0, m_Count = 0;
    uint64_t m_LastReportMs = 0;
    unsigned m_AutomaticReports = 0;
    Summary m_Summary;
};
}
