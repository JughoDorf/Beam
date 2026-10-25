#include "beamnetworkfeedback.h"
#include "backend/nvhttp.h"
#include "backend/nvcomputer.h"
#include <QNetworkAccessManager>
#include <QReadLocker>
#include <QThread>
#include <chrono>
#include <algorithm>
#include <thread>

static uint64_t monotonicMs() {
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
void BeamNetworkTelemetry::publish(uint32_t received, uint32_t lost, int decodeUs, uint32_t rttMs) {
    static_assert(std::atomic<uint64_t>::is_always_lock_free && std::atomic<int>::is_always_lock_free,
                  "Decoder telemetry must use lock-free counters");
    ++sequence_;
    received_ += received; lost_ += lost;
    decodeUs_ = std::clamp(decodeUs, 0, 1000000); at_ = monotonicMs();
    rttMs_ = int(std::min<uint32_t>(10000, rttMs));
    ++sequence_;
    // A counted wake cannot be lost between checking the sequence and sleeping.
    wake_.release();
}
BeamNetworkTelemetry::Snapshot BeamNetworkTelemetry::snapshot() {
    for (;;) {
        const auto before = sequence_.load();
        if (before & 1) { std::this_thread::yield(); continue; }
        Snapshot value {received_.load(), lost_.load(), decodeUs_.load(), rttMs_.load(), at_.load(), before / 2};
        if (before == sequence_.load()) return value;
    }
}
void BeamNetworkTelemetry::observeFrame(uint32_t frameIndex, bool complete) {
    const auto stream = stream_.load();
    if (networkStream_ != stream) { networkStream_ = stream; haveFrame_ = false; }
    if (complete) {
        if (haveFrame_ && frameIndex == lastFrame_) completeFrame_ = true;
        return;
    }
    if (haveFrame_ && frameIndex == lastFrame_) return; // Another FEC block of this frame.
    const uint32_t delta = frameIndex - lastFrame_;
    ++networkSequence_;
    if (haveFrame_ && delta <= 100000) {
        networkReceived_ += completeFrame_ ? 1 : 0;
        networkLost_ += delta - (completeFrame_ ? 1 : 0);
    }
    networkAt_ = monotonicMs();
    ++networkSequence_;
    lastFrame_ = frameIndex; haveFrame_ = true; completeFrame_ = false;
}
BeamNetworkTelemetry::Snapshot BeamNetworkTelemetry::networkSnapshot() {
    for (;;) {
        const auto before = networkSequence_.load();
        if (before & 1) { std::this_thread::yield(); continue; }
        Snapshot value {networkReceived_.load(), networkLost_.load(), 0, 0, networkAt_.load(), before / 2};
        if (before == networkSequence_.load()) return value;
    }
}
unsigned BeamNetworkTelemetry::beginStream(bool enabled) {
    const unsigned stream = ++stream_;
    poor = false; requested = enabled; reporting = false; supported = -1; budgetKbps = encoderKbps = frameLimitFps = 0;
    retryCount = 0;
    policyRevision = 0;
    stopped_ = false;
    wake_.release();return stream;
}
void BeamNetworkTelemetry::stop() { reporting = false; stopped_ = true; retryCount = 0; wake_.release(); }
bool BeamNetworkTelemetry::active(unsigned stream) const { return !stopped_ && stream_ == stream; }
bool BeamNetworkTelemetry::wait(unsigned stream, int milliseconds) {
    const auto deadline = monotonicMs() + std::max(0, milliseconds);
    while (active(stream)) {
        const auto now = monotonicMs();
        if (now >= deadline) break;
        wake_.tryAcquire(1, int(deadline - now));
    }
    return active(stream);
}
bool BeamNetworkTelemetry::waitForSample(unsigned stream, uint64_t sequence, int milliseconds) {
    // Drain old signals, then recheck the committed sequence before sleeping.
    // A concurrent publication is either visible here or leaves a semaphore token.
    const auto pending = wake_.available();
    if (pending) wake_.tryAcquire(pending);
    if (active(stream) && sequence_.load() / 2 == sequence) wake_.tryAcquire(1, std::max(0, milliseconds));
    return active(stream);
}
void beamStartNetworkFeedback(NvComputer* computer, const QString& channel,
                             const std::shared_ptr<BeamNetworkTelemetry>& data, unsigned stream) {
    NvAddress address; uint16_t port; QSslCertificate certificate;
    { QReadLocker lock(&computer->lock); address = computer->activeAddress; port = computer->activeHttpsPort; certificate = computer->serverCert; }
    // Only value snapshots cross the thread boundary. No Session/NvComputer pointer is retained.
    auto* thread = QThread::create([address, port, certificate, channel, data, stream] {
        QThread::currentThread()->setPriority(QThread::LowPriority);
        QNetworkAccessManager nam;
        NvHTTP http(address, port, certificate, true, &nam);http.setBeamChannel(channel);
        QString epoch;unsigned errors = 0, preparing = 0;
        uint64_t lastFeedbackReplyAt = 0;
        auto previous = data->snapshot();
        auto previousNetwork = data->networkSnapshot();
        const auto unavailable = [&] {
            data->reporting = false;
            // The server might have applied a report whose reply was lost.
            // Re-synchronize before fresh deltas; never replay ambiguous counts.
            epoch.clear();
            data->policyRevision = 0;
            errors = std::min(errors + 1, 16u);
            data->retryCount = errors;
        };
        while (data->active(stream)) {
            // New observations wake this worker, but never bypass the server's
            // minimum feedback interval after a late HTTP response. Measure from
            // receipt, so a slow reply followed by a fast one cannot compress
            // the arrival interval at the server and discard a new observation.
            const auto now = monotonicMs();
            if (lastFeedbackReplyAt && now - lastFeedbackReplyAt < 750 &&
                !data->wait(stream, int(750 - (now - lastFeedbackReplyAt)))) break;
            const auto sample = data->snapshot();
            const auto network = data->networkSnapshot();
            try {
                QString query = "hello=1";
                const auto& observation = network.at ? network : sample;
                const auto& acknowledged = network.at ? previousNetwork : previous;
                const bool fresh = observation.at && monotonicMs() - observation.at < 3000;
                const bool metricsFresh = sample.at && monotonicMs() - sample.at < 3000;
                const bool feedback = !epoch.isEmpty() && fresh && observation.sequence != acknowledged.sequence;
                if (feedback) {
                    const int frames = int(std::min<uint64_t>(100000, observation.received - acknowledged.received));
                    const int lost = int(std::min<uint64_t>(100000, observation.lost - acknowledged.lost));
                    query = QString("epoch=%1&rtt=%2&frames=%3&lost=%4&decode_us=%5&poor=%6")
                        .arg(epoch).arg(metricsFresh ? sample.rttMs : 0).arg(frames).arg(lost)
                        .arg(metricsFresh ? sample.decodeUs : 0).arg(data->poor ? 1 : 0);
                }
                const QString reply = http.beamNetworkFeedback(query);
                if (feedback) lastFeedbackReplyAt = monotonicMs();
                if (!data->active(stream)) break;
                if (NvHTTP::getXmlString(reply, "network_version") != "1") { data->supported = 0; break; }
                const bool ready = NvHTTP::getXmlString(reply, "network_ready") == "1";
                if (!ready) {
                    data->reporting = false; epoch.clear();
                    data->policyRevision = 0;
                    preparing = std::min(preparing + 1, 15u);
                    if (preparing >= 15) unavailable();
                }
                if (ready && NvHTTP::getXmlString(reply, "network_supported") != "1") { data->supported = 0; break; }
                if (ready) {
                    const auto next = NvHTTP::getXmlString(reply, "network_epoch");
                    if (next.size() != 32 || std::any_of(next.begin(), next.end(), [](QChar c) {
                        const auto v = c.unicode();return !((v >= '0' && v <= '9') || (v >= 'a' && v <= 'f') || (v >= 'A' && v <= 'F'));
                    })) break;
                    epoch = next; data->supported = 1;
                    data->reporting = NvHTTP::getXmlString(reply, "network_active") == "1";
                    data->budgetKbps = NvHTTP::getXmlString(reply, "network_budget_kbps").toInt();
                    data->encoderKbps = NvHTTP::getXmlString(reply, "network_video_kbps").toInt();
                    data->frameLimitFps = std::clamp(NvHTTP::getXmlString(reply, "network_fps_limit").toInt(), 0, 1000);
                    const int revision = NvHTTP::getXmlString(reply, "network_policy_revision").toInt();
                    data->policyRevision = revision > 0 && revision <= 1000000 ? revision : 0;
                    preparing = errors = 0; data->retryCount = 0;
                }
                previous = sample; previousNetwork = network;
            } catch (const GfeHttpResponseException& e) {
                if (!data->active(stream)) break;
                data->reporting = false;
                if (e.getStatusCode() == 404) data->supported = 0;
                if (e.getStatusCode() == 400 || e.getStatusCode() == 401 || e.getStatusCode() == 403 || e.getStatusCode() == 404 || e.getStatusCode() == 409) break;
                unavailable();
            } catch (const QtNetworkReplyException&) {
                if (!data->active(stream)) break;
                unavailable();
            }
            // A repeated mailbox snapshot is not a healthy zero-frame interval.
            // Hello requests retain capability/keepalive state without resetting
            // the server's congestion evidence or counting old frames twice.
            const int retryMs = errors ? 1000 << std::min(errors - 1, 3u) : 0;
            if (errors ? !data->wait(stream, retryMs) : !data->waitForSample(stream, sample.sequence, 1000)) break;
        }
        if (data->active(stream)) { data->reporting = false; data->retryCount = 0; }
    });
    QObject::connect(thread, &QThread::finished, thread, &QThread::deleteLater);
    thread->start();
}
