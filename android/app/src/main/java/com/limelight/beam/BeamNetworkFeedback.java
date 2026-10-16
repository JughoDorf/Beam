package com.limelight.beam;

import android.os.Process;
import android.os.SystemClock;
import java.util.concurrent.Executors;
import java.util.concurrent.ScheduledExecutorService;
import java.util.concurrent.TimeUnit;

/** One bounded worker. Native RTT is sampled by the decoder's existing stats
 * boundary; this worker never accesses a native connection during its teardown. */
public final class BeamNetworkFeedback implements AutoCloseable {
    private final BeamApi api;
    private final BeamNetworkStats source;
    private final ScheduledExecutorService worker = Executors.newSingleThreadScheduledExecutor(task -> {
        Thread thread = new Thread(() -> { Process.setThreadPriority(Process.THREAD_PRIORITY_BACKGROUND); task.run(); }, "Beam network feedback");
        thread.setDaemon(true);return thread;
    });
    private volatile boolean closed, poor;
    private boolean started;
    private String epoch = "";
    private int errors, preparing;
    private BeamNetworkStats.Snapshot previous;

    public BeamNetworkFeedback(BeamApi api, BeamNetworkStats source) { this.api=api;this.source=source; }
    public void setPoor(boolean value) { poor=value; }
    public synchronized void start() {
        if (closed || started) return;
        started=true;source.enabled=true;previous=source.snapshot();
        worker.scheduleWithFixedDelay(this::sample, 1000, 1000, TimeUnit.MILLISECONDS);
    }
    private void sample() {
        if (closed) return;
        try {
            BeamNetworkStats.Snapshot current=source.snapshot();
            String query="hello=1";
            if (!epoch.isEmpty()) {
                boolean fresh=current.at>0 && SystemClock.uptimeMillis()-current.at<3000;
                long received=fresh?Math.min(100000,Math.max(0,current.received-previous.received)):0;
                long missing=fresh?Math.min(100000,Math.max(0,current.lost-previous.lost)):0;
                query="epoch="+epoch+"&rtt="+current.rttMs+"&frames="+received+"&lost="+missing+
                        "&decode_us="+current.decodeUs+"&poor="+(poor?1:0);
            }
            BeamApi.NetworkState state=api.networkFeedback(query);
            if (closed) return;
            if (!state.ready) { if (++preparing>=15) close(); return; }
            if (!state.supported || !state.epoch.matches("[a-fA-F0-9]{32}")) { close();return; }
            epoch=state.epoch;previous=current;errors=0;
        } catch (BeamErrors.Status e) {
            // Legacy hosts and a replaced stream stay fixed; never rebind an old worker.
            if (e.code==401 || e.code==403 || e.code==404 || e.code==409 || ++errors>=5) close();
        } catch (Exception e) { if (++errors>=5) close(); }
    }
    @Override public synchronized void close() {
        if (closed) return;
        closed=true;source.enabled=false;worker.shutdownNow();api.cancelNetworkFeedback();
    }
}
