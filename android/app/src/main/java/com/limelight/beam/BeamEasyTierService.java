package com.limelight.beam;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.content.Intent;
import android.content.Context;
import android.content.pm.ServiceInfo;
import android.net.VpnService;
import android.net.ConnectivityManager;
import android.net.LinkProperties;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.net.NetworkInfo;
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
    private boolean routeEstablished;
    private ParcelFileDescriptor tun;
    private String localIp;
    private BeamEasyTierProfile profile;
    private long started;

    static JSONObject state() { return snapshot; }
    static boolean active() { return active; }
    private static void publish(JSONObject next) { snapshot = next; }
    static void requestStop(Context context) {
        if (active) context.startService(new Intent(context, BeamEasyTierService.class).setAction(STOP));
    }

    @Override public void onCreate() {
        super.onCreate();
        thread = new HandlerThread("Beam Internet"); thread.start(); worker = new Handler(thread.getLooper());
    }
    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        // No restart after process death, boot, or VPN revocation without an explicit tap.
        if (Build.VERSION.SDK_INT < 24 || intent == null || STOP.equals(intent.getAction())) { shutdown(); return START_NOT_STICKY; }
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
            if (closing) return;
            if (next.optBoolean("failed")) throw new IllegalStateException();
            String ip = next.optString("ipv4");
            if (profile.validClientIp(ip) && !ip.equals(localIp)) {
                // Join workers before closing the old fd during DHCP reassignment.
                if (tun != null) throw new IllegalStateException();
                Builder builder = new Builder().setSession("Beam").setMtu(1360).setBlocking(false)
                        .addAddress(ip, 24).addRoute(profile.subnet, 24).addAllowedApplication(getPackageName())
                        .allowFamily(android.system.OsConstants.AF_INET6);
                if (Build.VERSION.SDK_INT >= 29) builder.setMetered(false);
                tun = builder.establish();
                if (tun == null || !BeamEasyTierNative.attach(tun.getFd())) throw new IllegalStateException();
                localIp = ip;
            }
            // establish() creates the fd before ConnectivityService has installed
            // the app's VPN network. Publishing readiness immediately can send
            // the first connection through the previous underlying network.
            boolean ready = localIp != null && routeReady();
            if (ready) routeEstablished = true;
            if (!routeEstablished && android.os.SystemClock.elapsedRealtime() - started > 90000) throw new IllegalStateException();
            next.put("active", true).put("ready", ready).put("address", profile.serverAddress());
            publish(next);
            worker.postDelayed(this::poll, 3000);
        } catch (Exception | LinkageError failure) { fail(); }
    }
    private boolean routeReady() {
        ConnectivityManager manager = (ConnectivityManager)getSystemService(CONNECTIVITY_SERVICE);
        for (Network network : manager.getAllNetworks()) {
            NetworkCapabilities capabilities = manager.getNetworkCapabilities(network);
            if (capabilities == null || !capabilities.hasTransport(NetworkCapabilities.TRANSPORT_VPN)) continue;
            NetworkInfo info = manager.getNetworkInfo(network);
            LinkProperties links = manager.getLinkProperties(network);
            if (info == null || !info.isConnected() || links == null || links.getInterfaceName() == null) continue;
            boolean address = false, route = false;
            for (android.net.LinkAddress link : links.getLinkAddresses()) {
                if (localIp.equals(link.getAddress().getHostAddress()) && link.getPrefixLength()==24) address = true;
            }
            for (android.net.RouteInfo link : links.getRoutes()) {
                if (profile.subnet.equals(link.getDestination().getAddress().getHostAddress()) && link.getDestination().getPrefixLength()==24) route = true;
            }
            if (address && route) return true;
        }
        return false;
    }
    private void fail() {
        try { publish(new JSONObject().put("error", "Не удалось подключить сеть. Проверьте приглашение, доступность узлов и разрешение VPN.")); } catch (Exception ignored) {}
        shutdown();
    }
    private synchronized void shutdown() {
        if (closing) return;
        closing = true; worker.removeCallbacksAndMessages(null);
        if (!snapshot.has("error")) {
            try { publish(new JSONObject().put("stopping", true)); } catch (Exception ignored) {}
        }
        // Android binds an established VpnService. stopService()/stopSelf()
        // alone need not trigger onDestroy while that binding holds. Release
        // the tunnel explicitly, then end the foreground service.
        worker.post(() -> {
            try { if (nativeStarted) BeamEasyTierNative.stop(); } catch (LinkageError ignored) {}
            try { if (tun != null) tun.close(); } catch (java.io.IOException ignored) {}
            active = false;
            if (!snapshot.has("error")) publish(new JSONObject());
            stopForeground(true); stopSelf();
            thread.quitSafely();
        });
    }
    @Override public void onRevoke() { shutdown(); }
    @Override public void onDestroy() {
        shutdown();
        stopForeground(true); super.onDestroy();
    }
}
