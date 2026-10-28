#include "../../app/streaming/beamdiagnosticreport.h"
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QTemporaryDir>
#include <QThread>
#define SDL_MAIN_HANDLED
#include "SDL_compat.h"
#undef NDEBUG
#include <cassert>
#include <atomic>
#include <cstring>
#include <thread>
#include <iostream>

static QStringList waitFiles(const QString& folder, int minimum) {
    QElapsedTimer deadline; deadline.start();
    while (deadline.elapsed() < 5000) {
        const auto files = QDir(folder).entryList({"beam-session-*.json"}, QDir::Files);
        if (files.size() >= minimum) return files;
        QThread::msleep(10);
    }
    assert(false); return {};
}
int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    std::atomic<unsigned> writes{0};
    SDL_LogSetOutputFunction([](void* state, int, SDL_LogPriority, const char* message) {
        if (std::strstr(message, "diagnostic report saved:")) ++*static_cast<std::atomic<unsigned>*>(state);
    }, &writes);
    QTemporaryDir output; assert(output.isValid());
    BeamDiagnosticReport recorder(output.path());
    assert(!recorder.save("manual"));
    recorder.start(1920, 1080, 120, 20000, false);
    const uint32_t start = SDL_GetTicks();
    BeamDiagnostics::VideoWindow window;
    window.durationMs = 1001; window.targetFps = 120;
    window.receivedFps = window.decodedFps = window.renderedFps = 119.8;
    window.decodedFrames = 120; window.decodeMs = 0.5; window.renderMs = 8.3;
    window.receivedFrames = 120; window.reassemblyMs = 2.75;
    window.networkAdaptationRequested = true; window.networkAdaptationSupported = 1;
    window.networkAdaptationActive = false; window.networkBudgetKbps = 14000; window.networkVideoKbps = 10300;
    window.networkFrameLimitFps = 30;
    window.networkFeedbackRetryCount = 6;
    window.networkPolicyRevision = 10;
    recorder.publish(window, start + 1000);
    recorder.poll(start + 1000);
    // An idle wait is not event processing; stale video is null rather than repeated FPS.
    recorder.poll(start + 2000);
    assert(!recorder.save("../../bad"));
    assert(recorder.save("manual"));
    auto files = waitFiles(output.path(), 1);
    QFile saved(output.filePath(files[0])); assert(saved.open(QIODevice::ReadOnly));
    auto data = QJsonDocument::fromJson(saved.readAll()).object(); saved.close();
    assert(data["schema"].toInt() == 3 && data["requested_fps"].toInt() == 120);
    assert(data["network_feedback_revision"].toInt() == 7);
    assert(data["diagnostic_revision"].toInt() == 2);
    assert(data["startup_limit_ms"].toInt() == 30000 && data["startup_samples"].toArray().size() == 2);
    auto samples = data["samples"].toArray(); assert(samples.size() == 2);
    assert(samples[0].toObject()["video"].toObject()["received_fps"].toDouble() == 119.8);
    assert(samples[0].toObject()["video"].toObject()["frame_reassembly_mean_ms"].toDouble() == 2.75);
    assert(samples[1].toObject()["video"].isNull());
    const auto network = samples[0].toObject()["video"].toObject();
    assert(network["network_adaptation_requested"].toBool());
    assert(network["network_adaptation_supported"].toBool() && !network["network_adaptation_active"].toBool());
    assert(network["network_budget_kbps"].toInt() == 14000 && network["network_video_target_kbps"].toInt() == 10300);
    assert(network["network_frame_limit_fps"].toInt() == 30);
    assert(network["network_feedback_retry_count"].toInt() == 6);
    assert(network["network_policy_revision"].toInt() == 10);
    const auto summary = data["session_summary"].toObject();
    assert(summary["sample_count"].toInt() == 2 && summary["observed_video_windows"].toInt() == 1);
    assert(summary["unknown_video_windows"].toInt() == 1 && summary["last_known_policy_revision"].toInt() == 10);
    assert(summary["flagged_windows"].toObject()["network_feedback_retrying"].toInt() == 1);
    assert(samples[0].toObject()["flags"].toArray().contains("network_feedback_retrying"));
    assert(samples[1].toObject()["flags"].toArray().isEmpty());
    assert(samples[0].toObject()["video"].toObject()["rtt_ms"].isNull());
    assert(samples[0].toObject()["video_age_ms"].toInt() == 0);
    assert(samples[1].toObject()["video_age_ms"].toInt() == 1000);
    assert(!data.contains("hostname") && !data.contains("address") && !data.contains("username"));
    recorder.eventStarted(start + 5900); recorder.poll(start + 6100);
    files = waitFiles(output.path(), 2);
    const auto incident = QDir(output.path()).entryList({"*-incident-1.json"}, QDir::Files);
    assert(incident.size() == 1);
    QFile incidentFile(output.filePath(incident[0])); assert(incidentFile.open(QIODevice::ReadOnly));
    samples = QJsonDocument::fromJson(incidentFile.readAll()).object()["samples"].toArray(); incidentFile.close();
    assert(samples.last().toObject()["flags"].toArray().contains("client_event_processing"));
    // Producer and main consumer run concurrently; the decoder never waits for the consumer.
    std::thread producer([&] { for (unsigned i = 0; i < 100000; ++i) recorder.publish(window, start + 7000); });
    QElapsedTimer elapsed; elapsed.start();
    for (unsigned i = 0; i < 100000; ++i) recorder.poll(start + 6101 + i / 1000);
    producer.join();
    assert(elapsed.elapsed() < 5000);
    assert(recorder.save("finished")); waitFiles(output.path(), 3);
    // Atomic overwrite, bounded retention, unrelated files preserved.
    QFile unrelated(output.filePath("keep.txt")); assert(unrelated.open(QIODevice::WriteOnly)); unrelated.write("keep"); unrelated.close();
    for (unsigned i = 0; i < 14; ++i) {
        BeamDiagnosticReport other(output.path()); other.start(1280, 720, 60, 10000, true);
        other.poll(SDL_GetTicks() + 1000); assert(other.save("finished"));
    }
    QElapsedTimer deadline; deadline.start();
    while (writes.load() < 17 && deadline.elapsed() < 5000) QThread::msleep(10);
    assert(writes.load() == 17);
    const auto retained = QDir(output.path()).entryList({"beam-session-*.json"}, QDir::Files);
    assert(retained.size() == 12 && QFile::exists(output.filePath("keep.txt")));
    for (const auto& name : retained) {
        QFile file(output.filePath(name)); assert(file.size() <= 256 * 1024 && file.open(QIODevice::ReadOnly));
        assert(QJsonDocument::fromJson(file.readAll()).isObject());
    }
    BeamDiagnosticReport noVideo(output.path()); noVideo.start(1280, 720, 60, 10000, false);
    noVideo.poll(SDL_GetTicks() + 1000); assert(noVideo.save("manual"));
    deadline.restart();
    while (writes.load() < 18 && deadline.elapsed() < 5000) QThread::msleep(10);
    assert(writes.load() == 18);
    const auto noVideoFiles = QDir(output.path()).entryList({"*-manual.json"}, QDir::Files);
    assert(noVideoFiles.size() == 1);
    QFile noVideoFile(output.filePath(noVideoFiles[0])); assert(noVideoFile.open(QIODevice::ReadOnly));
    const auto unknown = QJsonDocument::fromJson(noVideoFile.readAll()).object()["samples"].toArray()[0].toObject();
    assert(unknown["video"].isNull() && unknown["video_age_ms"].isNull());
    QTemporaryDir cadenceOutput; assert(cadenceOutput.isValid());
    BeamDiagnosticReport cadence(cadenceOutput.path()); cadence.start(1280, 720, 60, 10000, false);
    const uint32_t cadenceStart = SDL_GetTicks();
    for (unsigned i = 0; i < 12; ++i) cadence.poll(cadenceStart + 1001 + i * 999);
    assert(cadence.save("manual"));
    const auto cadenceFiles = waitFiles(cadenceOutput.path(), 1);
    QFile cadenceFile(cadenceOutput.filePath(cadenceFiles[0])); assert(cadenceFile.open(QIODevice::ReadOnly));
    const auto cadenceSamples = QJsonDocument::fromJson(cadenceFile.readAll()).object()["samples"].toArray();
    assert(cadenceSamples.size() >= 10); // Clock rounding cannot repeatedly halve sampling frequency.
    deadline.restart();
    while (writes.load() < 19 && deadline.elapsed() < 5000) QThread::msleep(10);
    assert(writes.load() == 19); // The worker no longer refers to the stack-owned log callback state.
    QTemporaryDir stoppedOutput; assert(stoppedOutput.isValid());
    BeamDiagnosticReport stopped(stoppedOutput.path()); stopped.start(1920, 1080, 120, 20000, false);
    const uint32_t stoppedStart = SDL_GetTicks();
    window.networkAdaptationRequested = false;
    stopped.publish(window, stoppedStart + 1000); stopped.poll(stoppedStart + 1000);
    stopped.poll(stoppedStart + 11000);
    const auto stoppedFiles = waitFiles(stoppedOutput.path(), 1);
    QFile stoppedFile(stoppedOutput.filePath(stoppedFiles[0])); assert(stoppedFile.open(QIODevice::ReadOnly));
    const auto stoppedData = QJsonDocument::fromJson(stoppedFile.readAll()).object(); stoppedFile.close();
    const auto stoppedSample = stoppedData["samples"].toArray().last().toObject();
    assert(stoppedSample["video"].isNull() && stoppedSample["video_age_ms"].toInt() == 10000);
    assert(stoppedSample["flags"].toArray().contains("video_statistics_stale"));
    const auto stoppedSummary = stoppedData["session_summary"].toObject();
    assert(stoppedSummary["unknown_video_windows"].toInt() == 1);
    assert(stoppedSummary["flagged_windows"].toObject()["video_statistics_stale"].toInt() == 1);
    assert(stoppedSummary["flagged_windows"].toObject()["network_frames_lost"].toInt() == 0);
    deadline.restart();
    while (writes.load() < 20 && deadline.elapsed() < 5000) QThread::msleep(10);
    assert(writes.load() == 20);
    std::cout << "PASS: async JSON, private folder, no identities, unknown/stopped video, event/wait separation, concurrent mailbox, atomic writes, retention\n";
    return 0;
}
