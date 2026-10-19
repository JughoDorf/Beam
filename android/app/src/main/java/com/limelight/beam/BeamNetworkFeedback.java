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
    private final BeamNetworkFeedbackLoop loop;

    public BeamNetworkFeedback(BeamApi api, BeamNetworkStats source) {
        this.api=api;this.source=source;
        loop=new BeamNetworkFeedbackLoop(api::networkFeedback,source,SystemClock::uptimeMillis);
    }
    public void setPoor(boolean value) { poor=value; }
    public synchronized void start() {
        if (closed || started) return;
        started=true;source.enabled=true;
        worker.schedule(this::sample, 1000, TimeUnit.MILLISECONDS);
    }
    private void sample() {
        if (closed) return;
        int delay=loop.step(poor);
        if(delay<=0) { close();return; }
        synchronized(this) {
            if(!closed)worker.schedule(this::sample,delay,TimeUnit.MILLISECONDS);
        }
    }
    @Override public synchronized void close() {
        if (closed) return;
        closed=true;source.enabled=false;worker.shutdownNow();api.cancelNetworkFeedback();
    }
}
