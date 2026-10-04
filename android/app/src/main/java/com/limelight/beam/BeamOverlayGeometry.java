package com.limelight.beam;

/** Fit inside even a temporarily small window, including cutout/overscan margins. */
public final class BeamOverlayGeometry {
    private BeamOverlayGeometry() {}
    public static float clamp(float position, int extent, int button, int before, int after) {
        int available = Math.max(0, extent - button);
        int lower = Math.min(Math.max(0, before), available);
        int upper = Math.max(lower, available - Math.max(0, after));
        return Math.max(lower, Math.min(!Float.isNaN(position) && !Float.isInfinite(position) ? position : lower, upper));
    }
}
