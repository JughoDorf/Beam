#pragma once
#include "SDL_compat.h"
#include <bitset>
#include <set>

/** Retain ownership of a UI gesture after it closes the menu. This prevents
 * trailing button/key/touch releases from reaching the remote desktop. */
class BeamOverlayInput
{
public:
    void remember(const SDL_Event& event)
    {
        if (event.type == SDL_MOUSEBUTTONDOWN && event.button.button > 0 && event.button.button < 32)
            m_Mouse |= SDL_BUTTON(event.button.button);
        else if (event.type == SDL_KEYDOWN && event.key.keysym.scancode >= 0 && event.key.keysym.scancode < SDL_NUM_SCANCODES)
            m_Keys.set(event.key.keysym.scancode);
        else if (event.type == SDL_FINGERDOWN)
            m_Fingers.insert(event.tfinger.fingerId);
    }
    bool consumeTail(const SDL_Event& event)
    {
        if (event.type == SDL_MOUSEBUTTONUP && event.button.button > 0 && event.button.button < 32) {
            const Uint32 bit = SDL_BUTTON(event.button.button);
            if (m_Mouse & bit) { m_Mouse &= ~bit; return true; }
        }
        else if ((event.type == SDL_KEYUP || event.type == SDL_KEYDOWN) &&
                 event.key.keysym.scancode >= 0 && event.key.keysym.scancode < SDL_NUM_SCANCODES && m_Keys.test(event.key.keysym.scancode)) {
            if (event.type == SDL_KEYUP) m_Keys.reset(event.key.keysym.scancode);
            return true;
        }
        else if ((event.type == SDL_FINGERMOTION || event.type == SDL_FINGERUP) &&
                 m_Fingers.count(event.tfinger.fingerId)) {
            if (event.type == SDL_FINGERUP) m_Fingers.erase(event.tfinger.fingerId);
            return true;
        }
        return false;
    }
private:
    Uint32 m_Mouse = 0;
    std::bitset<SDL_NUM_SCANCODES> m_Keys;
    std::set<SDL_FingerID> m_Fingers;
};
