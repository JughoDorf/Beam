#pragma once

#include <cstdint>

/** Main-thread clipboard retries. Never sleeps or calls the clipboard on a worker.
 * Text and callbacks are supplied by the caller; tests use an in-memory clipboard.
 * Each focus change invalidates older replies and retries in this session. */
template<class Text>
class BeamClipboardSync
{
public:
    using Serial = std::uint64_t;
    enum class Result { None, Sent, Written, WriteFailed };

    void cancel()
    {
        ++m_Serial;
        m_Reading = m_Writing = false;
        m_Incoming = Text();
    }

    void requestLocal(std::uint32_t now)
    {
        cancel();
        m_Reading = true;
        m_Attempts = 0;
        m_Due = now;
    }

    Serial requestRemote()
    {
        cancel();
        return m_Serial;
    }

    void remoteArrived(Serial serial, const Text& text, std::uint32_t now)
    {
        if (serial != m_Serial || text == m_Synced) return;
        m_Incoming = text;
        m_Writing = true;
        m_Attempts = 0;
        m_Due = now;
    }

    void acknowledged(Serial serial, const Text& text)
    {
        if (serial == m_Serial) m_Synced = text;
    }

    /** Shorten the event wait only while a bounded retry is pending. */
    int waitMs(std::uint32_t now, int normalWait) const
    {
        if (!m_Reading && !m_Writing) return normalWait;
        const auto remaining = static_cast<std::int32_t>(m_Due - now);
        return remaining <= 0 ? 0 : (normalWait < remaining ? normalWait : static_cast<int>(remaining));
    }

    /** Perform at most one clipboard operation per event-loop iteration. */
    template<class Read, class Write, class Send>
    Result poll(std::uint32_t now, Read read, Write write, Send send)
    {
        if ((!m_Reading && !m_Writing) || static_cast<std::int32_t>(now - m_Due) < 0) return Result::None;
        ++m_Attempts;
        if (m_Reading) {
            const Text text = read();
            if (!text.isEmpty()) {
                m_Reading = false;
                if (text != m_Synced) {
                    send(m_Serial, text);
                    return Result::Sent;
                }
                return Result::None;
            }
        }
        else if (write(m_Incoming)) {
            m_Synced = m_Incoming;
            m_Incoming = Text();
            m_Writing = false;
            return Result::Written;
        }
        if (m_Attempts == 10) {
            const bool failedWrite = m_Writing;
            m_Reading = m_Writing = false;
            m_Incoming = Text();
            return failedWrite ? Result::WriteFailed : Result::None;
        }
        m_Due = now + 20;
        return Result::None;
    }

private:
    Serial m_Serial = 0;
    Text m_Synced, m_Incoming;
    std::uint32_t m_Due = 0;
    int m_Attempts = 0;
    bool m_Reading = false, m_Writing = false;
};
