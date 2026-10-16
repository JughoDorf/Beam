package com.limelight.beam;

import java.util.concurrent.atomic.AtomicReference;

/** Read-only publication at the existing video statistics boundary. */
public final class BeamNetworkStats {
    public static final class Snapshot {
        public final long received, lost, at;
        public final int decodeUs, rttMs;
        Snapshot(long received, long lost, int decodeUs, int rttMs, long at) {
            this.received=received; this.lost=lost; this.decodeUs=decodeUs; this.rttMs=rttMs; this.at=at;
        }
    }
    public volatile boolean enabled;
    private long received, lost;
    private final AtomicReference<Snapshot> latest = new AtomicReference<>(new Snapshot(0,0,0,0,0));
    public Snapshot snapshot() { return latest.get(); }
    public void publish(int frames, int missing, long decoderMs, long rttInfo, long now) {
        if (!enabled) return;
        received += Math.max(0, frames); lost += Math.max(0, missing);
        int decodeUs = frames > 0 ? (int)Math.min(1_000_000L, Math.max(0L,decoderMs)*1000/frames) : 0;
        int rtt = rttInfo < 0 ? 0 : (int)Math.min(10_000L, rttInfo >>> 32);
        latest.set(new Snapshot(received,lost,decodeUs,rtt,now));
    }
}
