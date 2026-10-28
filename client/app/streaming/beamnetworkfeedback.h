#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <QSemaphore>
#include <QString>

class NvComputer;

/** One bounded observation mailbox, one sleeping control worker per session.
 * Decoder publication never waits for HTTP, a mutex or a thread to finish. */
class BeamNetworkTelemetry {
public:
    struct Snapshot { uint64_t received = 0, lost = 0; int decodeUs = 0, rttMs = 0; uint64_t at = 0, sequence = 0; };
    void publish(uint32_t received, uint32_t lost, int decodeUs, uint32_t rttMs);
    Snapshot snapshot();
    void observeFrame(uint32_t frameIndex, bool complete);
    Snapshot networkSnapshot();
    unsigned beginStream(bool enabled = false);
    void stop();
    bool active(unsigned stream) const;
    bool wait(unsigned stream, int milliseconds);
    bool waitForSample(unsigned stream, uint64_t sequence, int milliseconds);
    std::atomic<bool> poor {false}, requested {false}, reporting {false};
    std::atomic<int> supported {-1}, budgetKbps {0}, encoderKbps {0}, frameLimitFps {0};
    std::atomic<int> policyRevision {0};  ///< Optional server revision; zero means unknown.
    std::atomic<unsigned> retryCount {0};
private:
    // One decoder producer, HTTP consumers. All fields are atomic so a reader
    // can retry a concurrent write without a C++ data race. Only readers retry;
    // publication never waits for a reader or drops an observation.
    std::atomic<uint64_t> sequence_ {0}, received_ {0}, lost_ {0}, at_ {0};
    std::atomic<int> decodeUs_ {0}, rttMs_ {0};
    std::atomic<uint64_t> networkSequence_ {0}, networkReceived_ {0}, networkLost_ {0}, networkAt_ {0};
    // Only the RTP receive thread touches these two fields. Each previous frame
    // is finalized once at the next frame, avoiding a boundary's false loss.
    // Completion means all RTP/FEC blocks arrived, even if the depacketizer
    // must discard this frame while waiting for a valid reference/IDR.
    uint32_t lastFrame_ = 0;
    unsigned networkStream_ = 0;
    bool haveFrame_ = false, completeFrame_ = false;
    QSemaphore wake_;
    std::atomic<unsigned> stream_ {0};
    std::atomic<bool> stopped_ {false};
};

void beamStartNetworkFeedback(NvComputer* computer, const QString& channel,
                              const std::shared_ptr<BeamNetworkTelemetry>& telemetry, unsigned stream);
