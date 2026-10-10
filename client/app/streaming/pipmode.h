#pragma once

// One automatic attempt per primary session. Unsupported sessions stay usable.
class BeamPipMode {
public:
    void arm(bool enabled, bool supported, bool auxiliary) { pending = enabled && supported && !auxiliary; }
    bool awaiting() const { return pending; }
    template<class Displays>
    int take(bool ready, bool independent, bool virtualMain, int main, const Displays& displays) {
        if (!pending || !ready) return 0;
        pending = false;
        if (!independent || virtualMain) return 0;
        for (const auto& display : displays)
            if (!display.beamVirtual && display.id > 0 && display.id != main) return display.id;
        return 0;
    }
private:
    bool pending = false;
};
