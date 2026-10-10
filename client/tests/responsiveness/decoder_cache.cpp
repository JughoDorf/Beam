// Remembered decoder probes: reused only for the same system fingerprint, never failures.
#include "../../app/streaming/beamdecodercache.h"

#include <cassert>
#include <iostream>

int main()
{
    const std::string system = "beam=2.1.2;os=10.0.26300;gpu=10de:28a0:0:161:9013:0;out=\\\\.\\DISPLAY1:0,0,1920,1200:1:12:8";
    const auto availability = BeamDecoderCache::key("availability", 0, 4, 0x100, 1920, 1080, 60);
    const auto properties = BeamDecoderCache::key("properties", 0, 0, 0x100, 1920, 1080, 60);
    assert(availability != properties);
    assert(availability != BeamDecoderCache::key("availability", 0, 4, 0x100, 1920, 1080, 120));

    BeamDecoderProbe probe;
    probe.availability = 2; probe.capabilities = 0x40; probe.colorspace = 1; probe.colorRange = 0; probe.alwaysFullScreen = false;

    // First connection: nothing remembered, results are stored.
    BeamDecoderCache first(system, "", {});
    BeamDecoderProbe found;
    assert(first.enabled() && !first.find(availability, found) && first.misses() == 1);
    first.store(availability, probe);
    first.store(properties, probe);
    BeamDecoderProbe failed; // availability 0: a failed probe
    first.store(BeamDecoderCache::key("availability", 0, 4, 0x2000, 1920, 1080, 60), failed);
    assert(first.dirty() && first.entries().size() == 2);

    // Next connection on the same system reuses everything.
    BeamDecoderCache second(system, first.fingerprint(), first.entries());
    assert(!second.dirty() && second.find(properties, found) && second.hits() == 1);
    assert(found.availability == 2 && found.capabilities == 0x40 && found.colorspace == 1 && !found.alwaysFullScreen);
    second.store(properties, probe);
    assert(!second.dirty()); // identical value: no settings write

    // A driver update, another display/HDR state or another Beam build drops every entry.
    BeamDecoderCache driver("beam=2.1.2;os=10.0.26300;gpu=10de:28a0:0:161:9014:0;out=\\\\.\\DISPLAY1:0,0,1920,1200:1:12:8",
                            first.fingerprint(), first.entries());
    assert(driver.dirty() && driver.entries().empty() && !driver.find(availability, found));

    // A stream decoder that disagrees clears the cache for the following connection.
    second.clear();
    assert(second.dirty() && second.entries().empty());

    // Damaged values are ignored, not trusted.
    BeamDecoderCache damaged(system, system, {{availability, "v1:2:x"}, {properties, "v1:3:0:0:0:0"}});
    assert(!damaged.find(availability, found) && !damaged.find(properties, found));
    assert(BeamDecoderProbe::parse(probe.serialize(), found) && found.capabilities == 0x40);

    // Disabled (no fingerprint): never answers and never stores.
    BeamDecoderCache disabled("", "", {});
    disabled.store(availability, probe);
    assert(!disabled.enabled() && disabled.entries().empty() && !disabled.find(availability, found));

    // Audio tests are keyed by endpoint, mix format and configuration without storing the device ID.
    const auto speakers = BeamDecoderCache::audioKey("{0.0.0.00000000}.{6a2c1b9e}|2|48000", 0x3020002);
    assert(speakers.rfind("audio-", 0) == 0 && speakers.find('{') == std::string::npos);
    assert(speakers != BeamDecoderCache::audioKey("{0.0.0.00000000}.{6a2c1b9e}|6|48000", 0x3020002)); // 5.1 mix
    assert(speakers != BeamDecoderCache::audioKey("{0.0.0.00000000}.{6a2c1b9e}|2|48000", 0x63F0006)); // surround request
    assert(speakers != BeamDecoderCache::audioKey("{0.0.0.00000000}.{headset}|2|48000", 0x3020002));

    // Bounded storage.
    BeamDecoderCache bounded(system, system, {});
    for (int i = 0; i < 70; i++) bounded.store(BeamDecoderCache::key("availability", 0, 4, i, 1920, 1080, 60), probe);
    assert(bounded.entries().size() <= BeamDecoderCache::MaxEntries);
    std::cout << "decoder probe cache checks passed\n";
}
