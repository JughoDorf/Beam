#pragma once

#include "settings/streamingpreferences.h"
#include "backend/computermanager.h"

#include "SDL_compat.h"

#include <Limelight.h>
#include <atomic>

// Beam: separate desktop/controller gates. View mode blocks keyboard, text,
// mouse, scroll, touch and pen; controllers require their own server grant.
// Controller mouse/keyboard emulation still passes through the desktop gate.
namespace BeamInputGate {
    inline std::atomic<bool> blocked {false};
    inline std::atomic<bool> gamepadBlocked {false};
}

#define BEAM_INPUT_GATED(fn, ...) \
    (BeamInputGate::blocked.load(std::memory_order_relaxed) ? 0 : fn(__VA_ARGS__))

#define BEAM_GAMEPAD_GATED(fn, ...) \
    (BeamInputGate::gamepadBlocked.load(std::memory_order_relaxed) ? 0 : fn(__VA_ARGS__))

#define LiSendControllerArrivalEvent(...) BEAM_GAMEPAD_GATED(LiSendControllerArrivalEvent, __VA_ARGS__)
#define LiSendControllerBatteryEvent(...) BEAM_GAMEPAD_GATED(LiSendControllerBatteryEvent, __VA_ARGS__)
#define LiSendControllerEvent(...) BEAM_GAMEPAD_GATED(LiSendControllerEvent, __VA_ARGS__)
#define LiSendControllerMotionEvent(...) BEAM_GAMEPAD_GATED(LiSendControllerMotionEvent, __VA_ARGS__)
#define LiSendControllerTouchEvent(...) BEAM_GAMEPAD_GATED(LiSendControllerTouchEvent, __VA_ARGS__)
#define LiSendControllerTouchEvent2(...) BEAM_GAMEPAD_GATED(LiSendControllerTouchEvent2, __VA_ARGS__)
#define LiSendHScrollEvent(...) BEAM_INPUT_GATED(LiSendHScrollEvent, __VA_ARGS__)
#define LiSendHighResHScrollEvent(...) BEAM_INPUT_GATED(LiSendHighResHScrollEvent, __VA_ARGS__)
#define LiSendHighResScrollEvent(...) BEAM_INPUT_GATED(LiSendHighResScrollEvent, __VA_ARGS__)
#define LiSendKeyboardEvent(...) BEAM_INPUT_GATED(LiSendKeyboardEvent, __VA_ARGS__)
#define LiSendKeyboardEvent2(...) BEAM_INPUT_GATED(LiSendKeyboardEvent2, __VA_ARGS__)
#define LiSendMouseButtonEvent(...) BEAM_INPUT_GATED(LiSendMouseButtonEvent, __VA_ARGS__)
#define LiSendMouseMoveAsMousePositionEvent(...) BEAM_INPUT_GATED(LiSendMouseMoveAsMousePositionEvent, __VA_ARGS__)
#define LiSendMouseMoveEvent(...) BEAM_INPUT_GATED(LiSendMouseMoveEvent, __VA_ARGS__)
#define LiSendMousePositionEvent(...) BEAM_INPUT_GATED(LiSendMousePositionEvent, __VA_ARGS__)
#define LiSendMultiControllerEvent(...) BEAM_GAMEPAD_GATED(LiSendMultiControllerEvent, __VA_ARGS__)
#define LiSendPenEvent(...) BEAM_INPUT_GATED(LiSendPenEvent, __VA_ARGS__)
#define LiSendScrollEvent(...) BEAM_INPUT_GATED(LiSendScrollEvent, __VA_ARGS__)
#define LiSendTouchEvent(...) BEAM_INPUT_GATED(LiSendTouchEvent, __VA_ARGS__)
#define LiSendUtf8TextEvent(...) BEAM_INPUT_GATED(LiSendUtf8TextEvent, __VA_ARGS__)

struct GamepadState {
    SDL_GameController* controller;
    SDL_JoystickID jsId;
    short index;

#if !SDL_VERSION_ATLEAST(2, 0, 9)
    SDL_Haptic* haptic;
    int hapticMethod;
    int hapticEffectId;
#endif

    SDL_TimerID mouseEmulationTimer;
    uint32_t lastStartDownTime;

    bool clickpadButtonEmulationEnabled;
    bool emulatedClickpadButtonDown;

#if SDL_VERSION_ATLEAST(2, 0, 14)
    uint8_t gyroReportPeriodMs;
    float lastGyroEventData[SDL_arraysize(SDL_ControllerSensorEvent::data)];
    uint32_t lastGyroEventTime;

    uint8_t accelReportPeriodMs;
    float lastAccelEventData[SDL_arraysize(SDL_ControllerSensorEvent::data)];
    uint32_t lastAccelEventTime;
#endif

    int buttons;
    short lsX, lsY;
    short rsX, rsY;
    unsigned char lt, rt;
};


struct DualSenseOutputReport{
    uint8_t validFlag0;
    uint8_t validFlag1;

    /* For DualShock 4 compatibility mode. */
    uint8_t motorRight;
    uint8_t motorLeft;

    /* Audio controls */
    uint8_t reserved[4];
    uint8_t muteButtonLed;

    uint8_t powerSaveControl;
    uint8_t rightTriggerEffectType;
    uint8_t rightTriggerEffect[DS_EFFECT_PAYLOAD_SIZE];
    uint8_t leftTriggerEffectType;
    uint8_t leftTriggerEffect[DS_EFFECT_PAYLOAD_SIZE];
    uint8_t reserved2[6];

    /* LEDs and lightbar */
    uint8_t validFlag2;
    uint8_t reserved3[2];
    uint8_t lightbarSetup;
    uint8_t ledBrightness;
    uint8_t playerLeds;
    uint8_t lightbarRed;
    uint8_t lightbarGreen;
    uint8_t lightbarBlue;
};

// activeGamepadMask is a short, so we're bounded by the number of mask bits
#define MAX_GAMEPADS 16

#define MAX_FINGERS 2

#define GAMEPAD_HAPTIC_METHOD_NONE 0
#define GAMEPAD_HAPTIC_METHOD_LEFTRIGHT 1
#define GAMEPAD_HAPTIC_METHOD_SIMPLERUMBLE 2

#define GAMEPAD_HAPTIC_SIMPLE_HIFREQ_MOTOR_WEIGHT 0.33
#define GAMEPAD_HAPTIC_SIMPLE_LOWFREQ_MOTOR_WEIGHT 0.8

class SdlInputHandler
{
public:
    explicit SdlInputHandler(StreamingPreferences& prefs, int streamWidth, int streamHeight);

    ~SdlInputHandler();

    void setWindow(SDL_Window* window);

    void handleKeyEvent(SDL_KeyboardEvent* event);

    void handleMouseButtonEvent(SDL_MouseButtonEvent* event);

    void handleMouseMotionEvent(SDL_MouseMotionEvent* event);

    void handleMouseWheelEvent(SDL_MouseWheelEvent* event);

    void handleControllerAxisEvent(SDL_ControllerAxisEvent* event);

    void handleControllerButtonEvent(SDL_ControllerButtonEvent* event);

    void handleControllerDeviceEvent(SDL_ControllerDeviceEvent* event);

#if SDL_VERSION_ATLEAST(2, 0, 14)
    void handleControllerSensorEvent(SDL_ControllerSensorEvent* event);

    void handleControllerTouchpadEvent(SDL_ControllerTouchpadEvent* event);
#endif

#if SDL_VERSION_ATLEAST(2, 24, 0)
    void handleJoystickBatteryEvent(SDL_JoyBatteryEvent* event);
#endif

    void handleJoystickArrivalEvent(SDL_JoyDeviceEvent* event);

    void sendText(QString& string);

    void rumble(uint16_t controllerNumber, uint16_t lowFreqMotor, uint16_t highFreqMotor);

    void rumbleTriggers(uint16_t controllerNumber, uint16_t leftTrigger, uint16_t rightTrigger);

    void setMotionEventState(uint16_t controllerNumber, uint8_t motionType, uint16_t reportRateHz);

    void setControllerLED(uint16_t controllerNumber, uint8_t r, uint8_t g, uint8_t b);

    void setAdaptiveTriggers(uint16_t controllerNumber, DualSenseOutputReport *report);

    void handleTouchFingerEvent(SDL_TouchFingerEvent* event);

    int getAttachedGamepadMask();

    void raiseAllKeys();
    /** Release held host keys and mouse buttons before entering local controls. */
    void raiseAllInputs();

    void notifyMouseLeave();

    void notifyFocusLost();

    void notifyFocusGained();

    bool isCaptureActive();

    bool isSystemKeyCaptureActive();

    void setCaptureActive(bool active);

    bool isMouseInVideoRegion(int mouseX, int mouseY, int windowWidth = -1, int windowHeight = -1);

    void updateKeyboardGrabState();

    // Beam: viewing blocks desktop input; the gamepad has an independent gate.
    void setViewOnly(bool viewOnly);
    void setGamepadAllowed(bool allowed);

    // Beam: the stream was started again with another size (another screen)
    void setStreamSize(int width, int height);

    bool isViewOnly() const
    {
        return m_ViewOnly;
    }

    void updatePointerRegionLock();

    static
    QString getUnmappedGamepads();

private:
    enum KeyCombo {
        KeyComboQuit,
        KeyComboUngrabInput,
        KeyComboToggleFullScreen,
        KeyComboToggleStatsOverlay,
        KeyComboToggleMouseMode,
        KeyComboToggleCursorHide,
        KeyComboToggleMinimize,
        KeyComboPasteText,
        KeyComboTogglePointerRegionLock,
        KeyComboQuitAndExit,
        KeyComboToggleKeyboardGrab,
        KeyComboBeamToggleViewOnly,
        KeyComboBeamToggleBar,
        KeyComboMax
    };

    GamepadState*
    findStateForGamepad(SDL_JoystickID id);

    void sendGamepadState(GamepadState* state);

    void sendGamepadBatteryState(GamepadState* state, SDL_JoystickPowerLevel level);

    void handleAbsoluteFingerEvent(SDL_TouchFingerEvent* event);

    void emulateAbsoluteFingerEvent(SDL_TouchFingerEvent* event);

    void disableTouchFeedback();

    void handleRelativeFingerEvent(SDL_TouchFingerEvent* event);

    void performSpecialKeyCombo(KeyCombo combo);

    static
    Uint32 longPressTimerCallback(Uint32 interval, void* param);

    static
    Uint32 mouseEmulationTimerCallback(Uint32 interval, void* param);

    static
    Uint32 releaseLeftButtonTimerCallback(Uint32 interval, void* param);

    static
    Uint32 releaseRightButtonTimerCallback(Uint32 interval, void* param);

    static
    Uint32 dragTimerCallback(Uint32 interval, void* param);

    SDL_Window* m_Window = nullptr;
    bool m_ViewOnly = false;
    bool m_GamepadAllowed = false;
    bool m_MultiController;
    bool m_GamepadMouse;
    bool m_SwapMouseButtons;
    bool m_ReverseScrollDirection;
    bool m_SwapFaceButtons;

    bool m_NeedsManualCaptureOnLeave;
    bool m_MouseWasInVideoRegion;
    bool m_PendingMouseButtonsAllUpOnVideoRegionLeave;
    bool m_PointerRegionLockActive;
    bool m_PointerRegionLockToggledByUser;

    int m_GamepadMask;
    GamepadState m_GamepadState[MAX_GAMEPADS];
    QSet<short> m_KeysDown;
    QSet<int> m_MouseButtonsDown;
    bool m_FakeMouseCaptureActive;
    bool m_KeyboardCaptureActive;
    QString m_OldIgnoreDevices;
    QString m_OldIgnoreDevicesExcept;
    QStringList m_IgnoreDeviceGuids;
    StreamingPreferences::CaptureSysKeysMode m_CaptureSystemKeysMode;
    int m_MouseCursorCapturedVisibilityState;

    struct {
        KeyCombo keyCombo;
        SDL_Keycode keyCode;
        SDL_Scancode scanCode;
        bool enabled;
    } m_SpecialKeyCombos[KeyComboMax];

    SDL_TouchFingerEvent m_LastTouchDownEvent;
    SDL_TouchFingerEvent m_LastTouchUpEvent;
    SDL_TimerID m_LongPressTimer;
    int m_StreamWidth;
    int m_StreamHeight;
    bool m_AbsoluteMouseMode;
    bool m_AbsoluteTouchMode;
    bool m_DisabledTouchFeedback;

    SDL_TouchFingerEvent m_TouchDownEvent[MAX_FINGERS];
    SDL_TimerID m_LeftButtonReleaseTimer;
    SDL_TimerID m_RightButtonReleaseTimer;
    SDL_TimerID m_DragTimer;
    char m_DragButton;
    int m_NumFingersDown;

    static const int k_ButtonMap[];
};
