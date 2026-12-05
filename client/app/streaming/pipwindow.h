#pragma once

#include "SDL_compat.h"
#include <memory>
#include <optional>
#include <string>
#include <cstdint>

/** Native preview pane and local control mailbox. Video stays in an independent
 * Moonlight process; no decoded-frame copies or transport changes are involved.
 * Video windows have independent input queues. All methods are called on the SDL window thread. */
class BeamPipWindow {
public:
    struct Update {
        bool swap = false, focus = false, ended = false, detached = false;
        std::optional<SDL_Point> drop;
        int commandApp = 0;
        uint32_t commandSerial = 0, ackSerial = 0;
        bool ackSuccess = false;
    };
    static bool supported();
    static bool sourcePosition(const std::string& token, int& x, int& y);
    static bool validToken(const std::string& token);
    static std::unique_ptr<BeamPipWindow> create(SDL_Window* main, const std::string& token);
    static std::unique_ptr<BeamPipWindow> attach(SDL_Window* child, const std::string& token);
    ~BeamPipWindow();
    bool isOwner() const;
    bool ready() const;
    bool detachPending() const;
    int screen() const;
    void publishScreen(int app);
    void setProcessId(uint32_t pid);
    Update poll();
    bool handleEvent(const SDL_Event& event);
    uint32_t switchScreen(int app);
    void acknowledge(uint32_t serial, bool success);
    void close();
    void detach(std::optional<SDL_Point> drop = std::nullopt);
    void requestSwap();
    void setVisible(bool visible);
private:
    struct Impl;
    explicit BeamPipWindow(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m;
};
