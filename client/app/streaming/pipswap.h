#pragma once
#include <cstdint>

/** Two acknowledged switches, scoped to the main and mini channels. A stale
 * reply or a second click cannot swap just one side of another transaction. */
class BeamPipSwap {
public:
    struct Result { bool completed; int rollback; };
    bool begin(int main, int mini, uint32_t now) {
        if (busy() || main <= 0 || mini <= 0 || main == mini) return false;
        m_Main = main; m_Mini = mini; m_Started = now; m_Phase = 1; m_Serial = 0;
        return true;
    }
    int mainFinished(int app, bool success) {
        if (m_Phase != 1 || app != m_Mini) return 0;
        m_Phase = success ? 2 : 0;
        return success ? m_Main : 0;
    }
    void command(uint32_t serial) { m_Serial = serial; }
    Result miniFinished(uint32_t serial, bool success) {
        if (m_Phase != 2 || !m_Serial || serial != m_Serial) return {false, 0};
        m_Phase = 0;
        return {true, success ? 0 : m_Main};
    }
    bool expired(uint32_t now) const { return busy() && now - m_Started > 15000; }
    bool busy() const { return m_Phase != 0; }
    void cancel() { m_Phase = 0; m_Serial = 0; }
private:
    int m_Phase = 0, m_Main = 0, m_Mini = 0;
    uint32_t m_Started = 0, m_Serial = 0;
};
