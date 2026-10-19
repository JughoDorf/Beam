#include "../../app/streaming/beamdiagnostics.h"
#undef NDEBUG
#include <cassert>
#include <iostream>

using namespace BeamDiagnostics;
int main() {
    Sample sample; sample.hasVideo = true;
    sample.video.targetFps = 120; sample.video.decodedFrames = 120;
    sample.video.receivedFps = sample.video.decodedFps = sample.video.renderedFps = 120;
    assert(History::classify(sample) == 0);
    // Static desktop, a V-sync bound display and unknown/no-video data are not faults.
    sample.video.receivedFps = sample.video.decodedFps = sample.video.renderedFps = 2;
    sample.video.decodedFrames = 2; sample.video.renderMs = 16.7;
    assert(History::classify(sample) == 0);
    sample.hasVideo = false; sample.video.networkDropPercent = 100;
    assert(History::classify(sample) == 0);
    sample.maxEventMs = 250; assert(History::classify(sample) == SlowEvent);
    sample.hasVideo = true; sample.maxEventMs = 0;
    assert(History::classify(sample) == NetworkFramesLost);
    sample.video.networkDropPercent = 0; sample.video.pacingDropPercent = 3;
    assert(History::classify(sample) == PacingFramesDropped);
    sample.video.pacingDropPercent = 0; sample.video.decodeMs = 12; sample.video.decodedFrames = 120;
    assert(History::classify(sample) == SlowDecode);
    sample.video.decodeMs = 0; sample.video.queueMs = 51;
    assert(History::classify(sample) == LongQueue);
    sample.video.queueMs = 0; sample.video.hostLatencyFrames = 10; sample.video.hostMaxMs = 90;
    assert(History::classify(sample) == SlowHost);
    sample.video.hostLatencyFrames = 0; sample.video.renderMs = 40;
    assert(History::classify(sample) == SlowRender);
    sample.video.renderMs = 0;
    sample.video.networkAdaptationRequested=true;sample.video.networkAdaptationSupported=1;
    for(unsigned retry:{0u,1u,2u}) {
        sample.video.networkFeedbackRetryCount=retry;
        assert(History::classify(sample)==0);
    }
    sample.video.networkFeedbackRetryCount=3;
    assert(History::classify(sample)==FeedbackRetrying);
    sample.video.networkAdaptationActive=true;assert(History::classify(sample)==0);
    sample.video.networkAdaptationActive=false;sample.video.networkAdaptationSupported=0;
    assert(History::classify(sample)==0);
    sample.video.networkAdaptationSupported=-1;assert(History::classify(sample)==0);
    sample.video.networkAdaptationSupported=1;sample.video.networkAdaptationRequested=false;
    assert(History::classify(sample)==0);
    sample.video.networkAdaptationRequested=true;sample.hasVideo=false;
    assert(History::classify(sample)==0);
    sample.hasVideo=true;sample.elapsedMs=6000;
    History feedbackIncidents;feedbackIncidents.push(sample);
    assert(feedbackIncidents.automaticReportDue());
    sample.video.networkFeedbackRetryCount=0;sample.elapsedMs=7000;feedbackIncidents.push(sample);
    assert(!feedbackIncidents.automaticReportDue());
    History ring;
    // Simulate 24 hours, with no allocation or growth beyond 120 samples.
    for (uint64_t second = 1; second <= 86400; ++second) {
        sample.elapsedMs = second * 1000; ring.push(sample);
        assert(ring.size() <= History::Capacity);
    }
    assert(ring.size() == 120 && ring.at(0).elapsedMs == 86281000);
    assert(ring.startupSize() == 30 && ring.startupAt(0).elapsedMs == 1000 && ring.startupAt(29).elapsedMs == 30000);
    sample.elapsedMs += 180000; ring.push(sample);
    assert(ring.size() == 1); // A long stall does not retain history older than 2 minutes.
    assert(ring.startupSize() == 30 && ring.startupAt(0).elapsedMs == 1000);
    History incidents;
    sample.maxEventMs = 100;
    sample.elapsedMs = 4000; incidents.push(sample); assert(!incidents.automaticReportDue());
    sample.elapsedMs = 5000; incidents.push(sample); assert(incidents.automaticReportDue());
    assert(!incidents.automaticReportDue());
    sample.elapsedMs = 34999; incidents.push(sample); assert(!incidents.automaticReportDue());
    for (uint64_t second = 35; second <= 155; second += 30) {
        sample.elapsedMs = second * 1000; incidents.push(sample); assert(incidents.automaticReportDue());
    }
    sample.elapsedMs = 185000; incidents.push(sample); assert(!incidents.automaticReportDue());
    assert(incidents.automaticReports() == 6);
    std::cout << "PASS: static/unknown frames, separate fault hints, startup/cooldown, six-report cap and fixed 24-hour history\n";
}
