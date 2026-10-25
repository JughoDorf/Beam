// The production worker runs unchanged. Only HTTP replies are scripted; no real
// connection, credentials, installed client, input or display is accessed.
#include "streaming/beamnetworkfeedback.h"
#include "backend/nvcomputer.h"
#include <QCoreApplication>
#include <QUrlQuery>
#include <QXmlStreamReader>
#include <QThread>
#include <chrono>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
struct Request { QString query; Clock::time_point at, replied; };
std::mutex lock;
std::condition_variable changed;
std::vector<Request> requests;
int workers = 0;
int replyDelayMs = 0;
bool unsupported = false;
int frameCap = 30;
QString policyRevision = QStringLiteral("10");
unsigned failuresRemaining = 0, preparingRemaining = 0;
int terminalStatus = 0;
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
template<class Predicate> bool wait(Predicate predicate, int ms) {
    std::unique_lock<std::mutex> guard(lock);
    return changed.wait_for(guard, std::chrono::milliseconds(ms), predicate);
}
std::vector<Request> feedback() {
    std::lock_guard<std::mutex> guard(lock);
    std::vector<Request> result;
    for (const auto& r : requests) if (r.query.startsWith("epoch=")) result.push_back(r);
    return result;
}
struct Scope {
    std::shared_ptr<BeamNetworkTelemetry> data = std::make_shared<BeamNetworkTelemetry>();
    ~Scope() {
        data->stop();
        if (!wait([]{return workers == 0;}, 1000)) std::terminate();
        QCoreApplication::processEvents();
    }
};
}

NvHTTP::NvHTTP(NvAddress address, uint16_t, QSslCertificate certificate, bool uid, QNetworkAccessManager* nam) :
    m_Address(address), m_Nam(nam), m_ServerCert(certificate), m_UseTrueUid(uid) {
    { std::lock_guard<std::mutex> guard(lock); ++workers; }
    QObject::connect(nam, &QObject::destroyed, [] {
        { std::lock_guard<std::mutex> guard(lock); --workers; }
        changed.notify_all();
    });
}
QString NvHTTP::getXmlString(QString xml, QString tag) {
    QXmlStreamReader reader(xml);
    while (!reader.atEnd()) if (reader.readNext() == QXmlStreamReader::StartElement && reader.name() == tag)
        return reader.readElementText();
    return {};
}
QString NvHTTP::beamNetworkFeedback(const QString& query) {
    bool fixed, temporaryFailure, preparing;
    int delay, cap; size_t index; QString revision;
    {
        std::lock_guard<std::mutex> guard(lock);
        index = requests.size(); requests.push_back({query, Clock::now(), {}});
        fixed = unsupported; delay = query.startsWith("epoch=") ? replyDelayMs : 0; cap = frameCap; revision = policyRevision;
        temporaryFailure = failuresRemaining > 0;
        if (temporaryFailure) --failuresRemaining;
        preparing = preparingRemaining > 0;
        if (preparing) --preparingRemaining;
    }
    changed.notify_all();
    if (fixed) throw GfeHttpResponseException(404, "Scripted legacy server");
    if (terminalStatus) throw GfeHttpResponseException(terminalStatus, "Scripted terminal response");
    if (temporaryFailure) {
        if (index % 2) throw QtNetworkReplyException(QNetworkReply::TimeoutError, "Scripted timeout");
        throw GfeHttpResponseException(503, "Scripted temporary outage");
    }
    if (delay) QThread::msleep(delay);
    { std::lock_guard<std::mutex> guard(lock); requests[index].replied = Clock::now(); }
    changed.notify_all();
    QString body = "<root><network_version>1</network_version>";
    if (preparing) return body + "<network_ready>0</network_ready></root>";
    body += "<network_ready>1</network_ready>"
           "<network_supported>1</network_supported><network_epoch>0123456789abcdef0123456789abcdef</network_epoch>"
           "<network_active>1</network_active><network_budget_kbps>24000</network_budget_kbps>"
           "<network_video_kbps>18188</network_video_kbps>";
    if (cap >= 0) body += QString("<network_fps_limit>%1</network_fps_limit>").arg(cap);
    if (!revision.isNull()) body += QString("<network_policy_revision>%1</network_policy_revision>").arg(revision);
    return body + "</root>";
}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    try {
        {
            BeamNetworkTelemetry data;
            const auto old = data.beginStream(true);
            data.frameLimitFps = 30;
            data.retryCount = 6;
            data.policyRevision = 10;
            data.stop();
            const auto resumed = data.beginStream(true);
            require(data.active(resumed) && !data.active(old),
                    "Stopped telemetry cannot restart for a new stream generation");
            require(data.frameLimitFps == 0,"New stream retained an old emergency FPS limit");
            require(data.retryCount == 0,"New stream retained an old retry state");
            require(data.policyRevision == 0,"New stream retained the old server policy revision");
            data.observeFrame(100, false);
            data.observeFrame(100, false); // Same frame's second FEC block.
            data.observeFrame(100, true);
            data.observeFrame(101, false);
            data.observeFrame(103, false); // Incomplete 101 and entirely missing 102.
            const auto network = data.networkSnapshot();
            require(network.received == 1 && network.lost == 2,
                    "Network observer miscounted complete, missing or multi-block frames");
            BeamNetworkTelemetry wrap;
            wrap.observeFrame(UINT32_MAX, false); wrap.observeFrame(UINT32_MAX, true);
            wrap.observeFrame(0, false); wrap.observeFrame(0, true); wrap.observeFrame(1, false);
            require(wrap.networkSnapshot().received == 2 && wrap.networkSnapshot().lost == 0,
                    "Network observer miscounted the 32-bit frame-number wrap");
        }
        {
            // Statistics publication races with HTTP snapshots. Every frame
            // must survive contention, including the final observation if the
            // stream stops before there can be another publication.
            BeamNetworkTelemetry data;
            std::atomic<bool> done {false}, consistent {true};
            std::vector<std::thread> readers;
            for (int i = 0; i < 4; ++i) readers.emplace_back([&] {
                while (!done) {
                    const auto value = data.snapshot();
                    if (value.received != value.sequence * 80 || value.lost != value.sequence * 10)
                        consistent = false;
                }
            });
            constexpr uint32_t windows = 100000;
            for (uint32_t i = 0; i < windows; ++i) data.publish(80, 10, 1000, 43);
            done = true;
            for (auto& reader : readers) reader.join();
            const auto last = data.snapshot();
            require(consistent, "Snapshot mixed frame counts from different observation windows");
            require(last.received == uint64_t(windows) * 80 && last.lost == uint64_t(windows) * 10 &&
                    last.sequence == windows, "Concurrent HTTP snapshots discarded video/loss observations");
            std::cout << "PASS: all 100000 observation windows retained during concurrent reads\n";
        }
        {
            Scope scope;
            NvComputer computer;
            computer.activeAddress = NvAddress(QStringLiteral("127.0.0.1"), 47000);
            computer.activeHttpsPort = 46995;
            const auto generation = scope.data->beginStream(true);
            beamStartNetworkFeedback(&computer, "disposable-test", scope.data, generation);
            require(wait([]{return !requests.empty();}, 2000), "Worker did not start");
            // Deliberately offset publication from the worker's ordinary timer.
            QThread::msleep(200);
            require(scope.data->frameLimitFps == 30,"Server emergency FPS cap is missing from client telemetry");
            require(scope.data->policyRevision == 10,"Server policy revision is missing from telemetry");
            const auto published = Clock::now();
            scope.data->publish(75, 15, 1000, 43);
            require(wait([]{
                for (const auto& r : requests) if (r.query.startsWith("epoch=")) return true;
                return false;
            }, 400), "New loss window waits for the unrelated one-second HTTP timer");
            auto sent = feedback();
            require(sent.size() == 1, "One publication produced duplicate reports");
            require(std::chrono::duration_cast<std::chrono::milliseconds>(sent[0].at - published).count() < 400,
                    "Fresh loss notification was delayed");
            std::cout << "Fresh feedback notification: "
                      << std::chrono::duration_cast<std::chrono::milliseconds>(sent[0].at - published).count() << " ms\n";
            QUrlQuery first(sent[0].query);
            require(first.queryItemValue("frames") == "75" && first.queryItemValue("lost") == "15",
                    "The loss window was merged, discarded or counted twice");
            QThread::msleep(1100);
            require(feedback().size() == 1, "An unchanged observation sent an artificial zero-frame interval");
            { std::lock_guard<std::mutex> guard(lock); replyDelayMs = 350; }
            scope.data->publish(70, 20, 900, 50);
            require(wait([]{
                unsigned count = 0;
                for (const auto& r : requests) if (r.query.startsWith("epoch=")) ++count;
                return count >= 2;
            }, 400), "Second loss window was delayed");
            sent = feedback(); QUrlQuery second(sent.back().query);
            require(second.queryItemValue("frames") == "70" && second.queryItemValue("lost") == "20",
                    "Acknowledged frames leaked into the next report");
            QThread::msleep(50); scope.data->publish(40, 10, 1000, 20);
            QThread::msleep(30); scope.data->publish(40, 10, 1000, 20);
            require(wait([]{
                unsigned count = 0;
                for (const auto& r : requests) if (r.query.startsWith("epoch=")) ++count;
                return count >= 3;
            }, 1400), "A publication during the minimum interval was lost");
            sent = feedback(); require(sent.size() == 3, "Burst bypassed feedback rate limit");
            require(std::chrono::duration_cast<std::chrono::milliseconds>(sent[2].at - sent[1].at).count() >= 740,
                    "Feedback violated the server's minimum sampling interval");
            require(std::chrono::duration_cast<std::chrono::milliseconds>(sent[2].at - sent[1].replied).count() >= 740,
                    "Variable RTT made feedback arrive inside the server's minimum interval");
            QUrlQuery third(sent[2].query);
            require(third.queryItemValue("frames") == "80" && third.queryItemValue("lost") == "20",
                    "Rate-limited observations lost their cumulative counts");
            require(wait([]{return requests.back().replied != Clock::time_point{};}, 1000), "Scripted reply did not complete");
            scope.data->stop();
            require(wait([]{return workers == 0;}, 400), "Stop did not wake a sleeping worker");
            const auto count = feedback().size(); scope.data->publish(90, 0, 1000, 1); QThread::msleep(60);
            require(feedback().size() == count, "Stopped worker resumed sending");
            std::cout << "PASS: fresh window notification, no fabricated zero/duplicate samples, exact deltas, variable RTT/rate bound, cancellation\n";
        }
        {
            BeamNetworkTelemetry data;
            const auto stream=data.beginStream(true);
            const auto start=Clock::now();
            std::thread sleeper([&]{data.wait(stream,8000);});
            QThread::msleep(30);data.stop();sleeper.join();
            require(Clock::now()-start<std::chrono::milliseconds(400),"Long retry delay blocks session shutdown");
        }
        {
            std::lock_guard<std::mutex> guard(lock); requests.clear(); replyDelayMs = 0; frameCap = -1; policyRevision = QString();
        }
        {
            Scope scope; NvComputer computer;
            computer.activeAddress = NvAddress(QStringLiteral("127.0.0.1"), 47000); computer.activeHttpsPort = 46995;
            beamStartNetworkFeedback(&computer, "starved-video", scope.data, scope.data->beginStream(true));
            require(wait([]{return !requests.empty();}, 1000), "Starvation worker did not start");
            QThread::msleep(100);
            require(scope.data->frameLimitFps == 0,"Older feedback API fabricated an emergency FPS cap");
            require(scope.data->policyRevision == 0,"Older server fabricated a known policy revision");
            // Video packets keep arriving, but no frame can reach the decoder.
            // No decoder publication and no synthetic/fabricated frame counts.
            for (uint32_t frame = 1; frame <= 61; ++frame) scope.data->observeFrame(frame, false);
            require(wait([]{
                for (const auto& r : requests) if (r.query.startsWith("epoch=")) return true;
                return false;
            }, 1500), "Loss feedback stops when no complete frame reaches the decoder");
            QUrlQuery loss(feedback().back().query);
            require(loss.queryItemValue("frames") == "0" && loss.queryItemValue("lost") == "60",
                    "Starvation feedback did not carry actual unreconstructable frames");
            require(loss.queryItemValue("rtt") == "0" && loss.queryItemValue("decode_us") == "0",
                    "Starvation reused stale decoder/RTT measurements");
            const auto count = feedback().size();
            QThread::msleep(1100);
            require(feedback().size() == count, "Idle network observer fabricated fresh loss/zero windows");
            std::cout << "PASS: feedback continues for unreconstructable frames without decoder publication\n";
        }
        {
            std::lock_guard<std::mutex> guard(lock); requests.clear(); failuresRemaining=0;
        }
        {
            Scope scope;NvComputer computer;
            computer.activeAddress=NvAddress(QStringLiteral("127.0.0.1"),47000);computer.activeHttpsPort=46995;
            beamStartNetworkFeedback(&computer,"retry-test",scope.data,scope.data->beginStream(true));
            require(wait([]{return !requests.empty() && requests.back().replied!=Clock::time_point{};},1000),"Retry worker hello did not complete");
            QThread::msleep(40);
            {std::lock_guard<std::mutex> guard(lock);failuresRemaining=6;}
            scope.data->publish(30,30,1000,1);
            require(wait([]{return requests.size()>=8 && requests.back().replied!=Clock::time_point{};},45000),
                    "Temporary HTTP failures permanently stopped adaptation after five errors");
            QThread::msleep(40);
            auto sent=feedback();
            require(sent.size()==1,"Unacknowledged frame counts were replayed after a failed request");
            {
                std::lock_guard<std::mutex> guard(lock);
                const int expected[]{1000,2000,4000,8000,8000,8000};
                for(size_t i=2;i<8;i++) {
                    require(requests[i].query=="hello=1","Retry did not re-synchronize using hello");
                    require(std::chrono::duration_cast<std::chrono::milliseconds>(requests[i].at-requests[i-1].at).count()>=expected[i-2]-50,
                            "Failure retry bypassed its bounded backoff");
                }
            }
            require(scope.data->reporting,"Successful retry did not restore adaptation");
            require(scope.data->retryCount==0,"Successful retry did not clear its diagnostic state");
            scope.data->publish(13,7,1000,1);
            require(wait([]{unsigned n=0;for(const auto& r:requests)if(r.query.startsWith("epoch="))++n;return n>=2;},1500),
                    "Recovered worker did not forward the next fresh observation");
            QUrlQuery fresh(feedback().back().query);
            require(fresh.queryItemValue("frames")=="13" && fresh.queryItemValue("lost")=="7",
                    "Recovery mixed old ambiguous counts into a fresh interval");
            std::cout<<"PASS: six transient HTTP/timeout failures, bounded retry, hello resync, fresh deltas, no permanent stop\n";
        }
        {
            std::lock_guard<std::mutex> guard(lock);requests.clear();preparingRemaining=17;
        }
        {
            Scope scope;NvComputer computer;
            computer.activeAddress=NvAddress(QStringLiteral("127.0.0.1"),47000);computer.activeHttpsPort=46995;
            beamStartNetworkFeedback(&computer,"preparing-test",scope.data,scope.data->beginStream(true));
            require(wait([]{return requests.size()>=18 && requests.back().replied!=Clock::time_point{};},28000),
                    "Slow encoder readiness permanently stopped adaptation");
            QThread::msleep(40);
            require(scope.data->reporting,"Worker did not recover from a long preparation interval");
            std::cout<<"PASS: readiness after 17 replies recovers without reconnecting the stream\n";
        }
        {
            {std::lock_guard<std::mutex> guard(lock);requests.clear();}
            Scope scope;NvComputer computer;
            computer.activeAddress=NvAddress(QStringLiteral("127.0.0.1"),47000);computer.activeHttpsPort=46995;
            beamStartNetworkFeedback(&computer,"revoked-after-retry",scope.data,scope.data->beginStream(true));
            require(wait([]{return !requests.empty() && requests.back().replied!=Clock::time_point{};},1000),"Revocation fixture did not start");
            QThread::msleep(40);
            {std::lock_guard<std::mutex> guard(lock);failuresRemaining=1;}
            scope.data->publish(60,0,1000,1);
            require(wait([]{return requests.size()>=2;},1000),"Temporary failure was not attempted");
            QThread::msleep(40);
            require(scope.data->retryCount==1,"Temporary failure was not recorded");
            {std::lock_guard<std::mutex> guard(lock);terminalStatus=403;}
            require(wait([]{return workers==0;},1500),"Revoked access continued retrying");
            require(scope.data->retryCount==0 && !scope.data->reporting,"Terminal stop retained a false retrying diagnostic");
        }
        for(const QString revision:{QStringLiteral("10"),QStringLiteral("11"),QStringLiteral("invalid"),QStringLiteral("-2"),QStringLiteral("1000001")}) {
            {std::lock_guard<std::mutex> guard(lock);requests.clear();terminalStatus=0;policyRevision=revision;}
            Scope scope;NvComputer computer;
            computer.activeAddress=NvAddress(QStringLiteral("127.0.0.1"),47000);computer.activeHttpsPort=46995;
            beamStartNetworkFeedback(&computer,"revision-test",scope.data,scope.data->beginStream(true));
            require(wait([&]{return scope.data->supported==1;},1200),"Optional revision broke feedback compatibility");
            QThread::msleep(40);
            const int expected=revision=="10"?10:revision=="11"?11:0;
            require(scope.data->policyRevision==expected,"Optional policy revision is invalid or stale");
        }
        for(int status:{400,401,403,409}) {
            {std::lock_guard<std::mutex> guard(lock);requests.clear();terminalStatus=status;}
            Scope scope;NvComputer computer;
            computer.activeAddress=NvAddress(QStringLiteral("127.0.0.1"),47000);computer.activeHttpsPort=46995;
            beamStartNetworkFeedback(&computer,"terminal-test",scope.data,scope.data->beginStream(true));
            require(wait([]{return !requests.empty() && workers==0;},1500),"Terminal protocol/auth failure is being retried");
            require(requests.size()==1 && !scope.data->reporting,"Terminal response did not stop retries");
        }
        {
            std::lock_guard<std::mutex> guard(lock);terminalStatus=0;
        }
        {
            std::lock_guard<std::mutex> guard(lock); requests.clear(); unsupported = true;
        }
        {
            Scope scope; NvComputer computer;
            computer.activeAddress = NvAddress(QStringLiteral("127.0.0.1"), 47000); computer.activeHttpsPort = 46995;
            beamStartNetworkFeedback(&computer, "legacy-test", scope.data, scope.data->beginStream(true));
            require(wait([]{return !requests.empty() && workers == 0;}, 2000), "Legacy worker did not stop");
            require(scope.data->supported == 0 && !scope.data->reporting, "Legacy support state was incorrect");
        }
        std::cout << "PASS: legacy host fallback; no network or installed applications accessed\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n'; return 1;
    }
    return 0;
}
