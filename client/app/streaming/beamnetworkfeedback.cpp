#include "beamnetworkfeedback.h"
#include "backend/nvhttp.h"
#include "backend/nvcomputer.h"
#include <QNetworkAccessManager>
#include <QReadLocker>
#include <QThread>
#include <chrono>
#include <algorithm>

static uint64_t monotonicMs() {
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
void BeamNetworkTelemetry::publish(uint32_t received, uint32_t lost, int decodeUs, uint32_t rttMs) {
    std::unique_lock<std::mutex> guard(mutex_, std::try_to_lock);
    if (!guard.owns_lock()) return;
    latest_.received += received; latest_.lost += lost;
    latest_.decodeUs = std::clamp(decodeUs, 0, 1000000); latest_.at = monotonicMs();
    latest_.rttMs = int(std::min<uint32_t>(10000, rttMs));
    ++latest_.sequence;
    guard.unlock();
    wake_.notify_one();
}
BeamNetworkTelemetry::Snapshot BeamNetworkTelemetry::snapshot() {
    std::lock_guard<std::mutex> guard(mutex_);return latest_;
}
unsigned BeamNetworkTelemetry::beginStream(bool enabled) {
    poor = false; requested = enabled; reporting = false; supported = -1; budgetKbps = encoderKbps = 0;
    const unsigned stream = ++stream_;wake_.notify_all();return stream;
}
void BeamNetworkTelemetry::stop() { reporting = false; stopped_ = true; wake_.notify_all(); }
bool BeamNetworkTelemetry::active(unsigned stream) const { return !stopped_ && stream_ == stream; }
bool BeamNetworkTelemetry::wait(unsigned stream, int milliseconds) {
    std::unique_lock<std::mutex> lock(mutex_);
    wake_.wait_for(lock, std::chrono::milliseconds(milliseconds), [&]{return !active(stream);});
    return active(stream);
}
bool BeamNetworkTelemetry::waitForSample(unsigned stream, uint64_t sequence, int milliseconds) {
    std::unique_lock<std::mutex> lock(mutex_);
    wake_.wait_for(lock, std::chrono::milliseconds(milliseconds), [&]{return !active(stream) || latest_.sequence != sequence;});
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
        while (data->active(stream)) {
            // New observations wake this worker, but never bypass the server's
            // minimum feedback interval after a late HTTP response. Measure from
            // receipt, so a slow reply followed by a fast one cannot compress
            // the arrival interval at the server and discard a new observation.
            const auto now = monotonicMs();
            if (lastFeedbackReplyAt && now - lastFeedbackReplyAt < 750 &&
                !data->wait(stream, int(750 - (now - lastFeedbackReplyAt)))) break;
            const auto sample = data->snapshot();
            try {
                QString query = "hello=1";
                const bool fresh = sample.at && monotonicMs() - sample.at < 3000;
                const bool feedback = !epoch.isEmpty() && fresh && sample.sequence != previous.sequence;
                if (feedback) {
                    const int frames = int(std::min<uint64_t>(100000, sample.received - previous.received));
                    const int lost = int(std::min<uint64_t>(100000, sample.lost - previous.lost));
                    query = QString("epoch=%1&rtt=%2&frames=%3&lost=%4&decode_us=%5&poor=%6")
                        .arg(epoch).arg(sample.rttMs).arg(frames).arg(lost)
                        .arg(sample.decodeUs).arg(data->poor ? 1 : 0);
                }
                const QString reply = http.beamNetworkFeedback(query);
                if (feedback) lastFeedbackReplyAt = monotonicMs();
                if (!data->active(stream)) break;
                if (NvHTTP::getXmlString(reply, "network_version") != "1") { data->supported = 0; break; }
                const bool ready = NvHTTP::getXmlString(reply, "network_ready") == "1";
                if (!ready) data->reporting = false;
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
                }
                if (!ready && ++preparing >= 15) break;
                previous = sample;errors = 0;
            } catch (const GfeHttpResponseException& e) {
                if (!data->active(stream)) break;
                data->reporting = false;
                if (e.getStatusCode() == 404) data->supported = 0;
                if (e.getStatusCode() == 401 || e.getStatusCode() == 403 || e.getStatusCode() == 404 || e.getStatusCode() == 409) break;
                if (++errors >= 5) break;
            } catch (const QtNetworkReplyException&) {
                if (!data->active(stream)) break;
                data->reporting = false;
                if (++errors >= 5) break;
            }
            // A repeated mailbox snapshot is not a healthy zero-frame interval.
            // Hello requests retain capability/keepalive state without resetting
            // the server's congestion evidence or counting old frames twice.
            if (errors ? !data->wait(stream, 2000) : !data->waitForSample(stream, sample.sequence, 1000)) break;
        }
        if (data->active(stream)) data->reporting = false;
    });
    QObject::connect(thread, &QThread::finished, thread, &QThread::deleteLater);
    thread->start();
}
