#include <assert.h>
#include <stddef.h>
#include "Limelight-internal.h"

static_assert(MOUSE_MOVE_REL_MAGIC == 6 && MOUSE_MOVE_REL_MAGIC_GEN5 == 7 && MOUSE_MOVE_ABS_MAGIC == 5,
    "Update Rust input mouse magic values");
static_assert(MULTI_CONTROLLER_MAGIC == 13 && MULTI_CONTROLLER_MAGIC_GEN5 == 12 && SS_PEN_MAGIC == 0x55000003 &&
    SS_CONTROLLER_MOTION_MAGIC == 0x55000006 && UTF8_TEXT_EVENT_MAGIC == 23, "Update Rust input magic values");
static_assert(sizeof(NV_REL_MOUSE_MOVE_PACKET) == 12 && sizeof(NV_ABS_MOUSE_MOVE_PACKET) == 18 &&
    sizeof(SS_PEN_PACKET) == 36 && sizeof(NV_MULTI_CONTROLLER_PACKET) == 34 &&
    sizeof(SS_CONTROLLER_MOTION_PACKET) == 24 && sizeof(NV_INPUT_HEADER) == 8, "Update Rust input layouts");
static_assert(offsetof(NV_REL_MOUSE_MOVE_PACKET, deltaX) == 8 &&
    offsetof(NV_MULTI_CONTROLLER_PACKET, controllerNumber) == 10 &&
    offsetof(NV_MULTI_CONTROLLER_PACKET, activeGamepadMask) == 12 &&
    offsetof(NV_MULTI_CONTROLLER_PACKET, buttonFlags) == 16 &&
    offsetof(NV_MULTI_CONTROLLER_PACKET, buttonFlags2) == 30 &&
    offsetof(SS_PEN_PACKET, eventType) == 8 && offsetof(SS_PEN_PACKET, penButtons) == 10 &&
    offsetof(SS_CONTROLLER_MOTION_PACKET, controllerNumber) == 8 &&
    offsetof(SS_CONTROLLER_MOTION_PACKET, motionType) == 9 &&
    offsetof(SS_CONTROLLER_MOTION_PACKET, x) == 12, "Update Rust input field offsets");
static_assert(CTRL_CHANNEL_KEYBOARD == 2 && CTRL_CHANNEL_MOUSE == 3 && CTRL_CHANNEL_PEN == 4 &&
    CTRL_CHANNEL_TOUCH == 5 && CTRL_CHANNEL_UTF8 == 6, "Update Rust desktop input channel constants");
static_assert(MODIFIER_SHIFT == 1 && MODIFIER_CTRL == 2 && MODIFIER_ALT == 4 && MODIFIER_META == 8 &&
    LI_FF_PEN_TOUCH_EVENTS == 1 && LI_ERR_UNSUPPORTED == -5501, "Update Rust desktop input constants");
static_assert(sizeof(NV_MOUSE_BUTTON_PACKET) == 9 && sizeof(NV_KEYBOARD_PACKET) == 14 &&
    sizeof(NV_SCROLL_PACKET) == 14 && sizeof(SS_HSCROLL_PACKET) == 10 && sizeof(SS_TOUCH_PACKET) == 36 &&
    offsetof(SS_TOUCH_PACKET, rotation) == 10 && offsetof(SS_TOUCH_PACKET, pointerId) == 12 &&
    offsetof(SS_TOUCH_PACKET, x) == 16 && offsetof(SS_PEN_PACKET, x) == 12 &&
    offsetof(SS_PEN_PACKET, rotation) == 24 && offsetof(SS_PEN_PACKET, contactAreaMajor) == 28,
    "Update Rust desktop input packet layouts");
static_assert(LI_TOUCH_EVENT_HOVER == 0 && LI_TOUCH_EVENT_MOVE == 3 &&
    LI_MOTION_TYPE_GYRO == 2 && ENET_PACKET_FLAG_RELIABLE == 1, "Update Rust input flag values");
static_assert(LBQ_SUCCESS == 0 && LBQ_INTERRUPTED == 1 && LBQ_BOUND_EXCEEDED == 2,
    "Update Rust input result codes");
static_assert(CONTROLLER_MAGIC == 10 && C_HEADER_B == 0x1400 && C_TAIL_A == 0x9c && C_TAIL_B == 0x55 &&
    MC_HEADER_B == 0x1a && MC_MID_B == 0x14 && MC_TAIL_A == 0x9c && MC_TAIL_B == 0x55,
    "Update Rust GameStream controller constants");
static_assert(CTRL_CHANNEL_GAMEPAD_BASE == 16 && CTRL_CHANNEL_SENSOR_BASE == 32 && CTRL_CHANNEL_GENERIC == 0 &&
    MISC_FLAG == 0x200000 && SPECIAL_FLAG == 0x0400 && LI_CCAP_DUAL_TOUCHPAD == 0x100 &&
    LI_CCAP_TOUCHPAD == 8 && LI_FF_CONTROLLER_TOUCH_EVENTS == 2 && ENABLE_HAPTICS_MAGIC == 13,
    "Update Rust controller flags and channels");
static_assert(sizeof(NV_CONTROLLER_PACKET) == 28 && offsetof(NV_CONTROLLER_PACKET, leftStickX) == 14 &&
    offsetof(NV_CONTROLLER_PACKET, tailA) == 22 && offsetof(NV_MULTI_CONTROLLER_PACKET, leftStickX) == 20 &&
    sizeof(NV_HAPTICS_PACKET) == 10 && sizeof(SS_CONTROLLER_ARRIVAL_PACKET) == 16 &&
    offsetof(SS_CONTROLLER_ARRIVAL_PACKET, supportedButtonFlags) == 12 &&
    sizeof(SS_CONTROLLER_TOUCH_PACKET) == 28 && offsetof(SS_CONTROLLER_TOUCH_PACKET, pointerId) == 12 &&
    offsetof(SS_CONTROLLER_TOUCH_PACKET, x) == 16 && sizeof(SS_CONTROLLER_BATTERY_PACKET) == 12,
    "Update Rust controller packet layouts");
