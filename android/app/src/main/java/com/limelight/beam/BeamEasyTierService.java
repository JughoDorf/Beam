package com.limelight.beam;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.net.VpnService;
import android.os.Build;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.ParcelFileDescriptor;
import com.limelight.R;
import org.json.JSONObject;

/** Optional, user-started VPN. Native workers own routing/encryption; no video changes. */
public final class BeamEasyTierService extends VpnService {
    public static final String STOP = "io.beam.android.EASYTIER_STOP";
    private static final String CHANNEL = "beam_internet";
    private static final int NOTIFICATION = 2100;
    private static volatile JSONObject snapshot = new JSONObject();
    private static volatile boolean active;
    private HandlerThread thread;
    private Handler worker;
    private volatile boolean closing;
    private boolean nativeStarted;
    private ParcelFileDescriptor tun;
    private String localIp;
    private BeamEasyTierProfile profile;
    private long started;

    static JSONObject state() { return snapshot; }
    static boolean active() { return active; }
    private static void publish(JSONObject next) { snapshot = next; }

    @Override public void onCreate() {
        super.onCreate();
        thread = new HandlerThread("Beam Internet"); thread.start(); worker = new Handler(thread.getLooper());
    }
    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        // No restart after process death, boot, or VPN revocation without an explicit tap.
        if (Build.VERSION.SDK_INT < 24 || intent == null || STOP.equals(intent.getAction())) { stopSelf(); return START_NOT_STICKY; }
        if (active || closing) return START_NOT_STICKY;
        active = true;
        NotificationManager manager = (NotificationManager) getSystemService(NOTIFICATION_SERVICE);
        if (Build.VERSION.SDK_INT >= 26) manager.createNotificationChannel(new NotificationChannel(CHANNEL, "Beam · Интернет", NotificationManager.IMPORTANCE_LOW));
        Intent open = new Intent(this, BeamEasyTierActivity.class);
        Intent stop = new Intent(this, BeamEasyTierService.class).setAction(STOP);
        int pendingFlags = PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE;
        Notification.Builder notification = Build.VERSION.SDK_INT >= 26 ? new Notification.Builder(this, CHANNEL) : new Notification.Builder(this);
        notification.setSmallIcon(R.drawable.ic_beam_network).setContentTitle("Beam · Интернет").setContentText("Сеть Beam включена")
                .setOngoing(true).setContentIntent(PendingIntent.getActivity(this, 0, open, pendingFlags))
                .addAction(0, "Отключить", PendingIntent.getService(this, 1, stop, pendingFlags));
        if (Build.VERSION.SDK_INT >= 34) startForeground(NOTIFICATION, notification.build(), ServiceInfo.FOREGROUND_SERVICE_TYPE_SYSTEM_EXEMPTED);
        else startForeground(NOTIFICATION, notification.build());
        worker.post(() -> {
            try {
                profile = BeamEasyTierProfile.load(this);
                if (closing || prepare(this) != null) throw new IllegalStateException();
                nativeStarted = BeamEasyTierNative.start(profile.toml(), this);
                if (!nativeStarted) throw new IllegalStateException();
                started = android.os.SystemClock.elapsedRealtime(); poll();
            } catch (Exception | LinkageError failure) { fail(); }
        });
        return START_NOT_STICKY;
    }
    private void poll() {
        if (closing) return;
        try {
            JSONObject next = new JSONObject(BeamEasyTierNative.status(profile.serverIp()));
            if (next.optBoolean("failed")) throw new IllegalStateException();
            String ip = next.optString("ipv4");
            if (profile.validClientIp(ip) && !ip.equals(localIp)) {
                // Join workers before closing the old fd during DHCP reassignment.
                if (tun != null) throw new IllegalStateException();
                Builder builder = new Builder().setSession("Beam").setMtu(1360).setBlocking(false)
                        .addAddress(ip, 24).addRoute(profile.subnet, 24).addAllowedApplication(getPackageName());
                if (Build.VERSION.SDK_INT >= 29) builder.setMetered(false);
                tun = builder.establish();
                if (tun == null || !BeamEasyTierNative.attach(tun.getFd())) throw new IllegalStateException();
                localIp = ip;
            }
            if (localIp == null && android.os.SystemClock.elapsedRealtime() - started > 90000) throw new IllegalStateException();
            next.put("active", true).put("ready", localIp != null).put("address", profile.serverAddress());
            publish(next);
            worker.postDelayed(this::poll, 3000);
        } catch (Exception | LinkageError failure) { fail(); }
    }
    private void fail() {
        try { publish(new JSONObject().put("error", "Не удалось подключить сеть. Проверьте приглашение, доступность узлов и разрешение VPN.")); } catch (Exception ignored) {}
        stopSelf();
    }
    @Override public void onRevoke() { stopSelf(); }
    @Override public void onDestroy() {
        closing = true; worker.removeCallbacksAndMessages(null);
        worker.post(() -> {
            try { if (nativeStarted) BeamEasyTierNative.stop(); } catch (LinkageError ignored) {}
            try { if (tun != null) tun.close(); } catch (java.io.IOException ignored) {}
            active = false;
            if (!snapshot.has("error")) publish(new JSONObject());
            thread.quitSafely();
        });
        stopForeground(true); super.onDestroy();
    }
}
