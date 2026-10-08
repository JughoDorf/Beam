#include "../../app/streaming/beamscreenswitch.h"
#include <cstdio>
#include <cstdlib>
static void require(bool ok, const char* reason) { if (!ok) { std::fprintf(stderr, "FAIL: %s\n", reason); std::exit(1); } }
int main() {
    BeamScreenSwitch queue;
    require(!queue.request(1, 1) && !queue.busy(), "current monitor is a no-op");
    require(queue.request(2, 1) == 2 && queue.busy(), "first monitor starts immediately");
    require(!queue.request(3, 1) && !queue.request(4, 1), "no parallel switches");
    require(queue.finish(2) == 4 && queue.busy(), "last choice wins, intermediate monitor skipped");
    require(!queue.request(4, 2) && !queue.finish(4) && !queue.busy(), "repeated choice does not cause another request");
    require(queue.request(2, 4) == 2, "start another request");
    require(!queue.request(4, 4) && queue.finish(2) == 4, "return to original monitor while busy is retained");
    require(!queue.finish(4), "queue drains");
    require(queue.request(2, 4) == 2 && !queue.request(3, 4), "queued choice before failure");
    require(queue.finish(4) == 3, "failed request still permits next choice");
    require(!queue.request(-1, 4), "invalid choice ignored");
    require(!queue.request(2, 4), "pending request before closing");
    queue.close();
    require(!queue.finish(3) && !queue.busy() && !queue.request(4, 3), "closing discards pending and future requests");
    std::puts("PASS monitor switch order, coalescing, repeated choice, return, failure and close");
}
