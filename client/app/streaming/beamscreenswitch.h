#pragma once

// Owned by the session thread: one in-flight request and one latest choice.
class BeamScreenSwitch {
public:
    int request(int target, int current) {
        if (m_Closed || target <= 0) return 0;
        m_Pending = target;
        return m_Busy ? 0 : begin(current);
    }
    int finish(int current) { m_Busy = false; return begin(current); }
    bool busy() const { return m_Busy; }
    void close() { m_Closed = true; m_Pending = 0; }
private:
    int begin(int current) {
        const int target = m_Pending;
        m_Pending = 0;
        if (m_Closed || target == 0 || target == current) return 0;
        m_Busy = true;
        return target;
    }
    int m_Pending = 0;
    bool m_Busy = false, m_Closed = false;
};
