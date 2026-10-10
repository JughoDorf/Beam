#include "../../app/streaming/pipmode.h"
#include <vector>
#include <cassert>
#include <cstdio>
struct Display { int id; bool beamVirtual; };
int main() {
    const std::vector<Display> screens{{1,false},{2,true},{3,false},{4,false}};
    BeamPipMode mode;
    mode.arm(true,true,false);
    assert(!mode.take(false,true,false,1,screens));
    assert(mode.take(true,true,false,1,screens)==3);
    assert(!mode.take(true,true,false,1,screens));
    for (int enabled=0;enabled<2;++enabled)
    for (int supported=0;supported<2;++supported)
    for (int auxiliary=0;auxiliary<2;++auxiliary)
    for (int independent=0;independent<2;++independent)
    for (int virtualMain=0;virtualMain<2;++virtualMain) {
        mode.arm(enabled,supported,auxiliary);
        const bool allowed=enabled && supported && !auxiliary && independent && !virtualMain;
        assert(mode.take(true,independent,virtualMain,1,screens)==(allowed?3:0));
        assert(!mode.take(true,true,false,1,screens));
    }
    mode.arm(true,true,false);
    assert(mode.take(true,true,false,3,screens)==1);
    mode.arm(true,true,false);
    assert(!mode.take(true,true,false,1,std::vector<Display>{{1,false},{2,true}}));
    assert(!mode.take(true,true,false,1,screens)); // No reconnect/retry loop.
    puts("PASS BeamPiP automatic selection, startup readiness, 32 capability/role combinations and single-monitor fallback");
}
