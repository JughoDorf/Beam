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
    bool fixed;
    int delay; size_t index;
    {
        std::lock_guard<std::mutex> guard(lock);
        index = requests.size(); requests.push_back({query, Clock::now(), {}});
        fixed = unsupported; delay = query.startsWith("epoch=") ? replyDelayMs : 0;
    }
    changed.notify_all();
    if (fixed) throw GfeHttpResponseException(404, "Scripted legacy server");
    if (delay) QThread::msleep(delay);
    { std::lock_guard<std::mutex> guard(lock); requests[index].replied = Clock::now(); }
    changed.notify_all();
    return "<root><network_version>1</network_version><network_ready>1</network_ready>"
           "<network_supported>1</network_supported><network_epoch>0123456789abcdef0123456789abcdef</network_epoch>"
           "<network_active>1</network_active><network_budget_kbps>24000</network_budget_kbps>"
           "<network_video_kbps>18188</network_video_kbps></root>";
}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    try {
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
