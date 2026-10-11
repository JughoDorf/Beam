package com.limelight.beam;

import com.limelight.nvstream.av.audio.AudioRenderer;
import com.limelight.nvstream.jni.MoonBridge;

/**
 * The «Звук» switch of a session. The stream, its decoding and the original renderer
 * stay as they are; while the sound is off, decoded audio is not played, as on Windows.
 */
public final class BeamAudioRenderer implements AudioRenderer {
    private final AudioRenderer renderer;
    private volatile boolean muted;

    public BeamAudioRenderer(AudioRenderer renderer, boolean muted) { this.renderer = renderer; this.muted = muted; }
    public void setMuted(boolean muted) { this.muted = muted; }
    public boolean muted() { return muted; }

    @Override public int setup(MoonBridge.AudioConfiguration configuration, int sampleRate, int samplesPerFrame) {
        return renderer.setup(configuration, sampleRate, samplesPerFrame);
    }
    @Override public void start() { renderer.start(); }
    @Override public void stop() { renderer.stop(); }
    @Override public void playDecodedAudio(short[] audioData) { if (!muted) renderer.playDecodedAudio(audioData); }
    @Override public void cleanup() { renderer.cleanup(); }
}
