#pragma once

#include <string>

/** One startup fallback for a window that deliberately skipped Vulkan loading.
 * The successful hardware path never creates another window. A failed retry
 * cannot repeat on resize, and only a proven hardware recovery is remembered. */
class BeamWindowFallback {
public:
    void skippedVulkan(bool skipped) { m_Skipped = skipped; }

    template<typename RecreateWindow, typename CreateDecoder, typename IsHardware>
    bool recover(bool created, bool windowMayChange,
                 RecreateWindow recreateWindow, CreateDecoder createDecoder, IsHardware isHardware)
    {
        if (m_Checked) return created;
        m_Checked = true;
        // A working software decoder is also a usable session. Do not risk
        // replacing its window merely to attempt another hardware backend.
        if (!m_Skipped || !windowMayChange || created) return created;
        m_Retried = true;
        // A rejected replacement must leave the original window intact.
        if (!recreateWindow()) return created;
        const bool recovered = createDecoder();
        m_ProvenHardware = recovered && isHardware();
        return recovered;
    }

    bool retried() const { return m_Retried; }
    bool takeProvenHardware()
    {
        const bool proven = m_ProvenHardware;
        m_ProvenHardware = false;
        return proven;
    }

    static bool rememberedFor(const std::string& current, const std::string& stored)
    {
        return !current.empty() && current == stored;
    }

private:
    bool m_Skipped = false, m_Checked = false, m_Retried = false, m_ProvenHardware = false;
};
