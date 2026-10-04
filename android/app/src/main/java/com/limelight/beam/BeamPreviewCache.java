package com.limelight.beam;

import android.app.Activity;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.os.SystemClock;
import com.limelight.binding.PlatformBinding;
import com.limelight.nvstream.http.ComputerDetails;
import com.limelight.nvstream.http.PairingManager;
import java.util.HashMap;
import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/** Memory-only, bounded previews, only while the server list is visible. */
public final class BeamPreviewCache {
    public static final class Entry { public Bitmap image; public int screenCount; long attempted; boolean pending; }
    private final Activity activity;
    private final Runnable changed;
    private final ExecutorService worker = Executors.newFixedThreadPool(2);
    private final Map<String, Entry> entries = new HashMap<>();
    private final java.util.Set<BeamApi> calls = java.util.Collections.newSetFromMap(new java.util.concurrent.ConcurrentHashMap<BeamApi, Boolean>());
    private volatile boolean visible = true;
    private volatile boolean closed;
    private volatile int generation;
    public BeamPreviewCache(Activity activity, Runnable changed) { this.activity=activity; this.changed=changed; }
    public Entry get(ComputerDetails pc) {
        if (closed) return null;
        boolean permitted = pc.beamServer && pc.state == ComputerDetails.State.ONLINE && pc.pairState == PairingManager.PairState.PAIRED && pc.serverCert != null;
        if (!permitted) { entries.remove(pc.uuid); return null; }
        Entry entry = entries.get(pc.uuid);
        if (entry == null) { if (entries.size() >= 32) return null; entry = new Entry(); entries.put(pc.uuid, entry); }
        if (visible && !entry.pending && SystemClock.elapsedRealtime()-entry.attempted > 15000) {
            entry.pending=true; entry.attempted=SystemClock.elapsedRealtime();
            Entry captured=entry; ComputerDetails copy=new ComputerDetails(pc); int token=generation;
            worker.execute(() -> {
                if (!visible || token != generation) return;
                Bitmap image = null; int count = captured.screenCount;
                try {
                    BeamApi api=new BeamApi(copy,PlatformBinding.getCryptoProvider(activity)); calls.add(api);
                    try {
                        if (!visible || token != generation) return;
                        java.util.List<BeamApi.Screen> screens=api.screens(); count=screens.size();
                        // Refresh the live stream count immediately before requesting a capture.
                        String info=api.serverInfo();
                        if (visible && token == generation && BeamApi.number(BeamApi.tag(info,"BeamActiveSessions"))==0) {
                            for (BeamApi.Screen screen:screens) if (!screen.virtual) {
                                if (!visible || token != generation) return;
                                byte[] bytes=api.preview(screen.id);
                                if (bytes!=null) {
                                    BitmapFactory.Options bounds=new BitmapFactory.Options(); bounds.inJustDecodeBounds=true;
                                    BitmapFactory.decodeByteArray(bytes,0,bytes.length,bounds);
                                    if (bounds.outWidth>0 && bounds.outWidth<=256 && bounds.outHeight>0 && bounds.outHeight<=256) image=BitmapFactory.decodeByteArray(bytes,0,bytes.length);
                                }
                                break;
                            }
                        } else image=captured.image;
                    } finally { calls.remove(api); api.close(); }
                } catch (Exception ignored) { /* Preview failure never changes online/pairing status. */ }
                Bitmap result=image; int total=count;
                activity.runOnUiThread(() -> {
                    if (visible && token==generation && entries.get(copy.uuid)==captured) { captured.pending=false; captured.image=result; captured.screenCount=total; changed.run(); }
                });
            });
        }
        return entry;
    }
    public void visible(boolean value) {
        if (closed || value == visible) return;
        visible=value; generation++;
        if (!value) { for (BeamApi call:calls) call.close(); entries.clear(); }
    }
    public void close() { visible(false); closed = true; worker.shutdownNow(); }
}
