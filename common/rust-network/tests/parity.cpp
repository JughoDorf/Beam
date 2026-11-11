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
        trace.push_back({{rtt, fps - lost, lost, decode, random() % 5 == 0}, now, phase != 3});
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
    size_t feedback_count = 0, frame_count = 0;
    for (int fps : {1, 5, 15, 20, 30, 60, 120, 240, 360}) {
        for (int budget : {500, 1500, 2000, 28000, 80000, 1000000, 2000000}) {
            for (bool guard : {false, true}) {
                cpp_controller_t cpp(budget, fps, guard);
                rust_controller_t rust(budget, fps, guard);
                if (cpp.ceiling() != rust.ceiling() || cpp.floor() != rust.floor()) return EXIT_FAILURE;
                for (const auto& event : feedback_trace(fps, budget)) {
                    const auto expected = cpp.update(event.sample, event.now_ms, event.allow_recovery);
                    const auto actual = rust.update(event.sample, event.now_ms, event.allow_recovery);
                    if (actual != expected || rust.current() != cpp.current()) {
                        std::cerr << "Bitrate mismatch at " << event.now_ms << " ms, "
                                  << fps << " FPS, budget " << budget << ": " << expected << " vs " << actual << '\n';
                        return EXIT_FAILURE;
                    }
                    ++feedback_count;
                }
            }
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
    std::cout << "PASS: " << feedback_count << " feedback reports and " << frame_count << " frame events matched\n";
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
