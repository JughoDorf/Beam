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
        auto previous = data->snapshot();
        while (data->active(stream)) {
            try {
                QString query = "hello=1";
                auto sample = data->snapshot();
                if (!epoch.isEmpty()) {
                    const bool fresh = sample.at && monotonicMs() - sample.at < 3000;
                    const int frames = fresh ? int(std::min<uint64_t>(100000, sample.received - previous.received)) : 0;
                    const int lost = fresh ? int(std::min<uint64_t>(100000, sample.lost - previous.lost)) : 0;
                    query = QString("epoch=%1&rtt=%2&frames=%3&lost=%4&decode_us=%5&poor=%6")
                        .arg(epoch).arg(sample.rttMs).arg(frames).arg(lost)
                        .arg(sample.decodeUs).arg(data->poor ? 1 : 0);
                }
                const QString reply = http.beamNetworkFeedback(query);
                if (!data->active(stream)) break;
                if (NvHTTP::getXmlString(reply, "network_version") != "1") { data->supported = 0; break; }
                const bool ready = NvHTTP::getXmlString(reply, "network_ready") == "1";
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
                if (e.getStatusCode() == 404) data->supported = 0;
                if (e.getStatusCode() == 401 || e.getStatusCode() == 403 || e.getStatusCode() == 404 || e.getStatusCode() == 409) break;
                if (++errors >= 5) break;
            } catch (const QtNetworkReplyException&) { if (++errors >= 5) break; }
            if (!data->wait(stream, errors ? 2000 : 1000)) break;
        }
        if (data->active(stream)) data->reporting = false;
    });
    QObject::connect(thread, &QThread::finished, thread, &QThread::deleteLater);
    thread->start();
}
