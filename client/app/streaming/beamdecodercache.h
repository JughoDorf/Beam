#pragma once

#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <utility>

// Beam: results of test decoders remembered between connections. Without them every
// stream creates the same probe decoders again (about 0.7 s on Windows). Entries belong
// to one system fingerprint (Beam version, GPUs and drivers, displays and HDR state,
// OS build); a different fingerprint drops them all. Failed probes are never stored, so
// a transient failure cannot disable a codec. Qt-free so the policy is testable alone.
struct BeamDecoderProbe {
    int availability = 0; // 1 software, 2 hardware
    int capabilities = 0;
    int colorspace = 0;
    int colorRange = 0;
    bool alwaysFullScreen = false;

    std::string serialize() const
    {
        char text[96];
        std::snprintf(text, sizeof(text), "v1:%d:%d:%d:%d:%d", availability, capabilities, colorspace, colorRange,
                      alwaysFullScreen ? 1 : 0);
        return text;
    }

    static bool parse(const std::string& text, BeamDecoderProbe& probe)
    {
        if (text.compare(0, 3, "v1:") != 0) return false;
        long fields[5];
        const char* cursor = text.c_str() + 3;
        for (int i = 0; i < 5; i++) {
            char* end = nullptr;
            fields[i] = std::strtol(cursor, &end, 10);
            if (end == cursor || *end != (i < 4 ? ':' : '\0')) return false;
            cursor = end + (i < 4 ? 1 : 0);
        }
        if ((fields[0] != 1 && fields[0] != 2) || (fields[4] != 0 && fields[4] != 1)) return false;
        probe.availability = static_cast<int>(fields[0]);
        probe.capabilities = static_cast<int>(fields[1]);
        probe.colorspace = static_cast<int>(fields[2]);
        probe.colorRange = static_cast<int>(fields[3]);
        probe.alwaysFullScreen = fields[4] == 1;
        return true;
    }
};

class BeamDecoderCache {
public:
    static constexpr std::size_t MaxEntries = 64;

    BeamDecoderCache(std::string fingerprint, const std::string& storedFingerprint,
                     std::map<std::string, std::string> entries)
        : m_Fingerprint(std::move(fingerprint))
    {
        // Another system state (or a disabled cache) invalidates everything stored.
        if (!m_Fingerprint.empty() && storedFingerprint == m_Fingerprint && entries.size() <= MaxEntries) {
            m_Entries = std::move(entries);
        }
        else {
            m_Dirty = !entries.empty() || storedFingerprint != m_Fingerprint;
        }
    }

    bool enabled() const { return !m_Fingerprint.empty(); }
    bool dirty() const { return m_Dirty; }
    int hits() const { return m_Hits; }
    int misses() const { return m_Misses; }
    const std::string& fingerprint() const { return m_Fingerprint; }
    const std::map<std::string, std::string>& entries() const { return m_Entries; }

    static std::string key(const char* kind, int decoderSelection, int renderer, int format, int width, int height, int fps)
    {
        char text[128];
        std::snprintf(text, sizeof(text), "%s-%d-%d-%d-%dx%d-%d", kind, decoderSelection, renderer, format, width, height, fps);
        return text;
    }

    // Audio device test of one playback endpoint (ID and mix format) and stream audio configuration.
    static std::string audioKey(const std::string& endpoint, int audioConfiguration)
    {
        unsigned long long hash = 1469598103934665603ULL; // FNV-1a keeps device IDs out of settings keys
        for (const unsigned char c : endpoint) {
            hash = (hash ^ c) * 1099511628211ULL;
        }
        char text[64];
        std::snprintf(text, sizeof(text), "audio-%016llx-%x", hash, static_cast<unsigned>(audioConfiguration));
        return text;
    }

    bool find(const std::string& key, BeamDecoderProbe& probe)
    {
        const auto entry = m_Entries.find(key);
        if (!enabled() || entry == m_Entries.end() || !BeamDecoderProbe::parse(entry->second, probe)) {
            ++m_Misses;
            return false;
        }
        ++m_Hits;
        return true;
    }

    void store(const std::string& key, const BeamDecoderProbe& probe)
    {
        if (!enabled() || (probe.availability != 1 && probe.availability != 2)) return;
        if (m_Entries.size() >= MaxEntries && !m_Entries.count(key)) m_Entries.clear();
        const auto value = probe.serialize();
        auto& slot = m_Entries[key];
        if (slot != value) {
            slot = value;
            m_Dirty = true;
        }
    }

    void clear()
    {
        if (!m_Entries.empty()) m_Dirty = true;
        m_Entries.clear();
    }

    void saved() { m_Dirty = false; }

private:
    std::string m_Fingerprint;
    std::map<std::string, std::string> m_Entries;
    bool m_Dirty = false;
    int m_Hits = 0, m_Misses = 0;
};
