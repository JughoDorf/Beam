package com.limelight.beam;

/** Loaded only when the user starts Internet connectivity. */
final class BeamEasyTierNative {
    static { System.loadLibrary("beam_easytier"); }
    static native boolean start(String config, BeamEasyTierService service);
    static native boolean attach(int fd);
    static native String status(String target);
    static native void stop();
    private BeamEasyTierNative() {}
}
