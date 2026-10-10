#include "../../app/streaming/beamclipboardsync.h"

#include <cstdio>
#include <cstdlib>
#include <string>

struct Text : std::string
{
    using std::string::string;
    bool isEmpty() const { return empty(); }
};
using Sync = BeamClipboardSync<Text>;
static void require(bool value, const char* message)
{
    if (!value) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

int main()
{
    Sync sync;
    int reads = 0, writes = 0, sends = 0, rendered = 0;
    Sync::Serial sentSerial = 0;
    Text sentText;
    auto read = [&] { ++reads; return reads == 10 ? Text("local") : Text(); };
    auto write = [&](const Text&) { ++writes; return writes == 10; };
    auto send = [&](Sync::Serial serial, const Text& text) { ++sends; sentSerial = serial; sentText = text; };

    sync.requestLocal(100);
    // A temporarily busy clipboard must leave the event loop free for frames and
    // input between all ten attempts. Repeated frame wakeups must not retry early.
    for (std::uint32_t now = 100; now <= 280; ++now) {
        sync.poll(now, read, write, send);
        if ((now - 100) % 8 == 0) ++rendered;
        require(sync.waitMs(now, 1000) >= 0, "nonnegative event wait");
    }
    require(reads == 10 && sends == 1 && writes == 0 && rendered == 23, "busy read permits 23 frame dispatches");
    require(sentText == "local" && sync.waitMs(280, 1000) == 1000, "retry wait disappears after success");
    sync.acknowledged(sentSerial, sentText);
    sync.requestLocal(300);
    sync.poll(300, [] { return Text("local"); }, write, send);
    require(sends == 1, "acknowledged local text is not echoed");

    auto serial = sync.requestRemote();
    sync.remoteArrived(serial, Text("remote"), 400);
    for (std::uint32_t now = 400; now <= 580; now += 20) sync.poll(now, read, write, send);
    require(writes == 10 && sync.waitMs(580, 1000) == 1000, "busy write is bounded and completes");
    sync.requestLocal(600);
    sync.poll(600, [] { return Text("remote"); }, write, send);
    require(sends == 1, "remote text is not bounced back");

    serial = sync.requestRemote();
    sync.remoteArrived(serial, Text("stale"), 700);
    sync.requestLocal(701);
    sync.poll(701, [] { return Text("new local"); }, write, send);
    sync.remoteArrived(serial, Text("stale response"), 702);
    sync.acknowledged(serial, Text("stale ack"));
    sync.poll(702, read, write, send);
    require(writes == 10 && sends == 2, "new focus cancels pending write and old HTTP replies");
    sync.acknowledged(sentSerial, sentText);
    sync.requestLocal(703);
    sync.poll(703, [] { return Text("new local"); }, write, send);
    require(sends == 2, "acknowledgement identifies the actual submitted text");

    serial = sync.requestRemote();
    sync.cancel(); // View-only, disabled clipboard or closing session.
    sync.remoteArrived(serial, Text("forbidden"), 800);
    sync.poll(800, read, write, send);
    require(writes == 10 && sync.waitMs(800, 1000) == 1000, "disable cancels late write and retries");

    serial = sync.requestRemote();
    sync.remoteArrived(serial, Text("unwritable"), 900);
    int failedWrites = 0;
    Sync::Result result = Sync::Result::None;
    for (std::uint32_t now = 900; now <= 1080; now += 20)
        result = sync.poll(now, read, [&](const Text&) { ++failedWrites; return false; }, send);
    require(failedWrites == 10 && result == Sync::Result::WriteFailed && sync.waitMs(1080, 1000) == 1000,
            "failed clipboard write stops after ten attempts");

    const auto beforeReads = reads;
    sync.requestLocal(1100);
    for (std::uint32_t now = 1100; now <= 1300; now += 20) sync.poll(now, [&] { ++reads; return Text(); }, write, send);
    require(reads == beforeReads + 10 && sends == 2 && sync.waitMs(1300, 1000) == 1000,
            "empty clipboard never sends or polls indefinitely");

    sync.requestLocal(0xfffffff0U);
    sync.poll(0xfffffff0U, [] { return Text(); }, write, send);
    require(sync.waitMs(0xfffffff1U, 1000) == 19 && sync.waitMs(3, 1000) == 1, "tick rollover retains deadline");
    sync.poll(3, [] { return Text("too early"); }, write, send);
    require(sends == 2, "no early retry across rollover");
    sync.poll(4, [] { return Text("after rollover"); }, write, send);
    require(sends == 3 && sync.waitMs(4, 1000) == 1000, "retry works across tick rollover");
    std::puts("PASS: nonblocking clipboard read/write, echo suppression, cancellation, stale replies, retry bounds, tick rollover");
}
