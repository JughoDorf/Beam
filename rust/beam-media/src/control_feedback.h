#pragma once

typedef struct {
    ConnListenerRumble rumble;
    ConnListenerRumbleTriggers triggers;
    ConnListenerSetMotionEventState motion;
    ConnListenerSetControllerLED led;
    ConnListenerSetAdaptiveTriggers adaptive;
    ConnListenerSetHdrMode hdr;
} BeamFeedbackCallbacks;

void beam_feedback_enqueue(int index, const uint8_t* payload, size_t length);
BeamFeedbackCallbacks beam_feedback_callbacks(void);
