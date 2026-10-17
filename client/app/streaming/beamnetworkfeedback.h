#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <QString>

class NvComputer;

/** One bounded observation mailbox, one sleeping control worker per session.
 * Decoder publication never waits for HTTP, a mutex or a thread to finish. */
class BeamNetworkTelemetry {
public:
    struct Snapshot { uint64_t received = 0, lost = 0; int decodeUs = 0, rttMs = 0; uint64_t at = 0, sequence = 0; };
    void publish(uint32_t received, uint32_t lost, int decodeUs, uint32_t rttMs);
    Snapshot snapshot();
    unsigned beginStream(bool enabled = false);
    void stop();
    bool active(unsigned stream) const;
    bool wait(unsigned stream, int milliseconds);
    bool waitForSample(unsigned stream, uint64_t sequence, int milliseconds);
    std::atomic<bool> poor {false}, requested {false}, reporting {false};
    std::atomic<int> supported {-1}, budgetKbps {0}, encoderKbps {0};
private:
    std::mutex mutex_;
    std::condition_variable wake_;
    Snapshot latest_;
    std::atomic<unsigned> stream_ {0};
    std::atomic<bool> stopped_ {false};
};

void beamStartNetworkFeedback(NvComputer* computer, const QString& channel,
                              const std::shared_ptr<BeamNetworkTelemetry>& telemetry, unsigned stream);
