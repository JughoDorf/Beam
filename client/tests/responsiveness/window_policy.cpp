#include "../../app/streaming/beamwindowpolicy.h"
#undef NDEBUG
#include <cassert>
#include <iostream>

struct Startup {
    BeamWindowFallback policy;
    int windows = 0, decoders = 0;
    bool replacement = true, decoder = true, hardware = true;

    bool run(bool created, bool windowMayChange = true)
    {
        return policy.recover(created, windowMayChange,
            [&] { ++windows; return replacement; },
            [&] { ++decoders; return decoder; }, [&] { return hardware; });
    }
};

int main()
{
    // Normal startup is still exactly one original decoder/window, with no new work.
    Startup normal; normal.policy.skippedVulkan(true);
    assert(normal.run(true) && !normal.policy.retried());
    assert(normal.windows == 0 && normal.decoders == 0 && !normal.policy.takeProvenHardware());
    // A later resize/device reset must not replace the HWND used by the live session.
    assert(!normal.run(false) && normal.windows == 0);

    // A stale positive hardware probe must recover in this connection, not the next one.
    Startup stale; stale.policy.skippedVulkan(true);
    assert(stale.run(false));
    assert(stale.windows == 1 && stale.decoders == 1 && stale.policy.retried());
    assert(stale.policy.takeProvenHardware() && !stale.policy.takeProvenHardware());
    assert(!stale.run(false) && stale.windows == 1 && stale.decoders == 1);

    // A working automatic software fallback remains usable; its HWND is never replaced.
    Startup software; software.policy.skippedVulkan(true);
    assert(software.run(true) && software.windows == 0 && software.decoders == 0);
    assert(!software.policy.takeProvenHardware());

    // A Vulkan loader failure does not repeatedly replace windows or retry decoders.
    Startup noLoader; noLoader.policy.skippedVulkan(true); noLoader.replacement = false;
    assert(!noLoader.run(false) && noLoader.windows == 1 && noLoader.decoders == 0);
    assert(!noLoader.policy.takeProvenHardware());
    assert(!noLoader.run(false) && noLoader.windows == 1);

    // A failed decoder or software-only result is not proof Vulkan is required.
    Startup failed; failed.policy.skippedVulkan(true); failed.decoder = false;
    assert(!failed.run(false) && failed.windows == 1 && failed.decoders == 1);
    assert(!failed.policy.takeProvenHardware());
    Startup stillSoftware; stillSoftware.policy.skippedVulkan(true); stillSoftware.hardware = false;
    assert(stillSoftware.run(false) && !stillSoftware.policy.takeProvenHardware());

    // Explicit Vulkan/software/BEAM_VULKAN_WINDOW overrides do not enter this retry.
    Startup original;
    assert(original.run(true) && original.windows == 0 && original.decoders == 0);
    Startup activePip; activePip.policy.skippedVulkan(true);
    assert(!activePip.run(false, false) && activePip.windows == 0);

    const std::string fingerprint = "beam=2.3.4;os=10.0;gpu=8086:driver1;out=1920x1080";
    assert(BeamWindowFallback::rememberedFor(fingerprint, fingerprint));
    for (const auto& changed : {"beam=2.4.0;os=10.0;gpu=8086:driver1;out=1920x1080",
                               "beam=2.3.4;os=10.0;gpu=8086:driver2;out=1920x1080",
                               "beam=2.3.4;os=10.0;gpu=8086:driver1;out=2560x1440", "true", ""})
        assert(!BeamWindowFallback::rememberedFor(fingerprint, changed));
    assert(!BeamWindowFallback::rememberedFor("", ""));
    std::cout << "PASS: bounded same-session window fallback, software retention, live-window guard and scoped capability\n";
}
