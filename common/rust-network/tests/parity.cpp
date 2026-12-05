#include "client/app/streaming/beamframeobserver.h"
#include "server/src/beam/network_adaptation.h"

#include <array>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <random>
#include <string_view>
#include <vector>

namespace {
using beam::network::cpp_controller_t;
using beam::network::rust_controller_t;
using beam::network::sample_t;

struct Feedback {
    sample_t sample;
    uint64_t now_ms;
    bool allow_recovery;
    bool encoder_overshooting;
};

std::vector<Feedback> feedback_trace(int fps, uint32_t seed) {
    std::mt19937 random(seed);
    constexpr std::array intervals {0, 300, 749, 750, 1000, 1000, 1000, 1000, 2500, 6000, 6001};
    constexpr std::array losses {0, 95, 0, 0, 1, 6, 16, 0};
    std::vector<Feedback> trace;
    uint64_t now = 0;
    for (int i = 0; i < 8192; ++i) {
        const int phase = (i / 160) % losses.size();
        const int lost = fps * losses[phase] / 100;
        const int rtt = phase == 6 ? 80 + int(random() % 150) : 1 + int(random() % 5);
        const int decode = phase == 7 ? 1000000 : 600;
        const int interval = phase == 2 || phase == 3 ? 1000 : intervals[random() % intervals.size()];
        now += interval;
        trace.push_back({{rtt, fps - lost, lost, decode, random() % 5 == 0}, now, phase != 3, phase == 6});
    }
    return trace;
}

struct FrameEvent {
    uint32_t stream, frame;
    bool complete;
};

std::vector<FrameEvent> frame_trace(uint32_t seed) {
    std::mt19937 random(seed);
    std::vector<FrameEvent> trace;
    uint32_t stream = 1;
    uint32_t frame = UINT32_MAX - 4;
    for (int i = 0; i < 8192; ++i) {
        if (i % 1024 == 1023) {
            ++stream;
            frame = 1;
            trace.push_back({stream, frame, true}); // Unmatched completion in a new stream.
        }
        trace.push_back({stream, frame, false});
        if (random() % 3 == 0) trace.push_back({stream, frame, false});
        if (random() % 7 != 0) trace.push_back({stream, frame, true});
        frame += i % 293 == 292 ? 100001 : 1 + (random() % 31 == 0);
    }
    return trace;
}

template<class Observer>
uint64_t count_frames(const std::vector<FrameEvent>& trace) {
    Observer observer;
    uint64_t sum = 0;
    for (const auto& event : trace) {
        const auto delta = observer.observe(event.stream, event.frame, event.complete);
        sum += delta.received + delta.lost + delta.new_frame;
    }
    return sum;
}

template<class Controller>
uint64_t measure_policy(const std::vector<Feedback>& trace) {
    Controller controller(28000, 120, true);
    uint64_t sum = 0;
    for (const auto& report : trace) {
        sum += controller.update(report.sample, report.now_ms, report.allow_recovery);
    }
    return sum;
}

template<class Work>
void benchmark(std::string_view name, size_t events, Work work) {
    constexpr int repeats = 256;
    const auto start = std::chrono::steady_clock::now();
    uint64_t checksum = 0;
    for (int i = 0; i < repeats; ++i) checksum += work();
    const auto ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start);
    std::cout << name << ": " << ns.count() / (repeats * events) << " ns/event, checksum " << checksum << '\n';
}
} // namespace

int main(int argc, char** argv) {
    cpp_controller_t cpp_start(4000, 30, true, 1000);
    rust_controller_t rust_start(4000, 30, true, 1000);
    if (cpp_start.current() != 1000 || rust_start.current() != 1000) return EXIT_FAILURE;
    for (uint64_t now = 0; now <= 90000; now += 1000) {
        const auto expected = cpp_start.feedback({30, 30, 0, 3000, false}, now, false);
        const auto actual = rust_start.feedback({30, 30, 0, 3000, false}, now, false);
        if (expected.budget_kbps != actual.budget_kbps || expected.limit_fps != actual.limit_fps) {
            std::cerr << "Initial budget recovery mismatch at " << now << " ms\n";
            return EXIT_FAILURE;
        }
    }
    if (rust_start.current() != 4000) return EXIT_FAILURE;

    size_t feedback_count = 0, frame_count = 0, limited_count = 0;
    for (int fps : {1, 5, 15, 20, 30, 60, 120, 240, 360}) {
        for (int budget : {500, 1500, 2000, 28000, 80000, 1000000, 2000000}) {
            for (bool guard : {false, true}) {
                cpp_controller_t cpp(budget, fps, guard);
                rust_controller_t rust(budget, fps, guard);
                cpp_controller_t cpp_stream(budget, fps, guard);
                rust_controller_t rust_stream(budget, fps, guard);
                if (cpp.ceiling() != rust.ceiling() || cpp.floor() != rust.floor()) return EXIT_FAILURE;
                for (const auto& event : feedback_trace(fps, budget)) {
                    const auto expected = cpp.update(event.sample, event.now_ms, event.allow_recovery);
                    const auto actual = rust.update(event.sample, event.now_ms, event.allow_recovery);
                    if (actual != expected || rust.current() != cpp.current()) {
                        std::cerr << "Bitrate mismatch at " << event.now_ms << " ms, "
                                  << fps << " FPS, budget " << budget << ": " << expected << " vs " << actual << '\n';
                        return EXIT_FAILURE;
                    }
                    const auto expected_stream = cpp_stream.feedback(event.sample, event.now_ms, event.encoder_overshooting);
                    const auto actual_stream = rust_stream.feedback(event.sample, event.now_ms, event.encoder_overshooting);
                    if (actual_stream.budget_kbps != expected_stream.budget_kbps || actual_stream.limit_fps != expected_stream.limit_fps) {
                        std::cerr << "Stream policy mismatch at " << event.now_ms << " ms, " << fps << " FPS, budget " << budget
                                  << ": bitrate " << expected_stream.budget_kbps << " vs " << actual_stream.budget_kbps
                                  << ", cadence " << expected_stream.limit_fps << " vs " << actual_stream.limit_fps << '\n';
                        return EXIT_FAILURE;
                    }
                    limited_count += actual_stream.limit_fps > 0;
                    ++feedback_count;
                }
            }
        }
    }
    if (limited_count == 0) {
        std::cerr << "Feedback trace never reached the emergency cadence path\n";
        return EXIT_FAILURE;
    }
    std::mt19937 timer_random(1000);
    beam::network::cpp_frame_admission_t cpp_admission;
    beam::network::frame_admission_t rust_admission;
    beam::network::cpp_keyframe_recovery_t cpp_recovery;
    beam::network::keyframe_recovery_t rust_recovery;
    constexpr std::array rates {0, 15, 30, 60, 120, 1000, 1200};
    constexpr unsigned deadlines = 100'000;
    uint64_t now_ns = 0;
    for (unsigned i = 0; i < deadlines; ++i) {
        const int fps = rates[(i / 500) % rates.size()];
        now_ns += timer_random() % 20'000'000;
        const auto wait_ns = cpp_admission.wait_ns(now_ns, fps);
        const bool allowed = wait_ns == 0;
        if (rust_admission.wait_ns(now_ns, fps) != wait_ns || rust_admission.wait_ns(now_ns, fps) != wait_ns) {
            std::cerr << "Frame admission mismatch at " << now_ns << " ns, " << fps << " FPS\n";
            return EXIT_FAILURE;
        }
        if (allowed && i % 19 != 0) {
            cpp_admission.sent(now_ns);
            rust_admission.sent(now_ns);
        }
        const auto now = beam::network::keyframe_recovery_t::clock::time_point(
            std::chrono::nanoseconds(static_cast<int64_t>(now_ns) - 20'000'000));
        if (i % 7 == 0) {
            cpp_recovery.request();
            rust_recovery.request();
        }
        const bool keyframe = cpp_recovery.ready(now);
        if (rust_recovery.pending() != cpp_recovery.pending() || rust_recovery.ready(now) != keyframe) {
            std::cerr << "Keyframe recovery mismatch at " << now_ns << " ns\n";
            return EXIT_FAILURE;
        }
        if (keyframe && i % 19 != 0) {
            cpp_recovery.submitted(now);
            rust_recovery.submitted(now);
        }
    }
    for (uint32_t seed = 1; seed <= 32; ++seed) {
        CppBeamFrameObserver cpp;
        RustBeamFrameObserver rust;
        for (const auto& event : frame_trace(seed)) {
            const auto expected = cpp.observe(event.stream, event.frame, event.complete);
            const auto actual = rust.observe(event.stream, event.frame, event.complete);
            if (actual.new_frame != expected.new_frame || actual.received != expected.received || actual.lost != expected.lost) {
                std::cerr << "Frame mismatch at stream " << event.stream << ", frame " << event.frame << '\n';
                return EXIT_FAILURE;
            }
            ++frame_count;
        }
    }
    std::cout << "PASS: " << feedback_count << " bitrate and combined feedback reports (" << limited_count
              << " cadence limits), " << deadlines << " frame admission and keyframe steps, and "
              << frame_count << " receive-side events matched\n";
    if (argc == 2 && std::string_view(argv[1]) == "--benchmark") {
        const auto frames = frame_trace(1000);
        const auto reports = feedback_trace(120, 1000);
        const auto cpp_frames = [&] { return count_frames<CppBeamFrameObserver>(frames); };
        const auto rust_frames = [&] { return count_frames<RustBeamFrameObserver>(frames); };
        const auto cpp_policy = [&] { return measure_policy<cpp_controller_t>(reports); };
        const auto rust_policy = [&] { return measure_policy<rust_controller_t>(reports); };
        benchmark("C++ frames", frames.size(), cpp_frames);
        benchmark("Rust frames", frames.size(), rust_frames);
        benchmark("Rust frames", frames.size(), rust_frames);
        benchmark("C++ frames", frames.size(), cpp_frames);
        benchmark("C++ policy", reports.size(), cpp_policy);
        benchmark("Rust policy", reports.size(), rust_policy);
        benchmark("Rust policy", reports.size(), rust_policy);
        benchmark("C++ policy", reports.size(), cpp_policy);
    }
}
