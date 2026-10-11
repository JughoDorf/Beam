package com.limelight.beam;

import android.content.Context;
import android.util.Base64;
import org.json.JSONObject;
import java.nio.charset.StandardCharsets;

/** Disposable CI phone/API21/TV checks. Only synthetic profiles and the CI VPN gateway are used. */
final class BeamEasyTierChecks {
    private static String invitation(JSONObject json) {
        return "beam-easytier:v1:" + Base64.encodeToString(json.toString().getBytes(StandardCharsets.UTF_8), Base64.URL_SAFE | Base64.NO_WRAP | Base64.NO_PADDING);
    }
    private static JSONObject fixture() throws Exception {
        return new JSONObject().put("version", 1).put("network", "beam-" + new String(new char[32]).replace('\0', 'a'))
                .put("secret", new String(new char[64]).replace('\0', 'b')).put("subnet", "10.213.91.0")
                .put("peers", "tcp://node.example:11010 udp://[2001:db8::1]:11010").put("port", 49000).put("direct_only", false);
    }
    static String fixtureInvitation() throws Exception { return invitation(fixture()); }
    private static void reject(JSONObject json) throws Exception {
        try { new BeamEasyTierProfile(invitation(json)); } catch (Exception expected) { return; }
        throw new AssertionError("Invalid network invitation accepted");
    }
    static void run(Context context) throws Exception {
        BeamEasyTierProfile profile = new BeamEasyTierProfile(invitation(fixture()));
        if (!"10.213.91.1:49000".equals(profile.serverAddress())) throw new AssertionError("Server endpoint");
        if (!profile.validClientIp("10.213.91.2") || profile.validClientIp("10.213.91.1") || profile.validClientIp("10.213.91.256") || profile.validClientIp("10.214.91.3")) throw new AssertionError("DHCP address policy");
        String config = profile.toml();
        if (!config.contains("enable_encryption = true") || !config.contains("bind_device = false") ||
                !config.contains("enable_exit_node = false") || !config.contains("relay_network_whitelist = \"\"")) throw new AssertionError("VPN policy");
        // Inbound filter: the transport check below proves replies still pass on a real device.
        if (!config.contains("name = \"beam_client\"\nchain_type = 1\nenabled = true\ndefault_action = 2")) throw new AssertionError("Client inbound filter");
        reject(fixture().put("port", 49000.5)); reject(fixture().put("port", 65515));
        reject(fixture().put("extra", true)); reject(fixture().put("version", 2));
        reject(fixture().put("subnet", "10.999.0.0")); reject(fixture().put("direct_only", "false"));
        reject(fixture().put("peers", "tcp://node:0")); reject(fixture().put("peers", "tcp://node:11010\nsecret=oops"));
        reject(fixture().put("network", "beam-evil\"")); reject(fixture().put("peers", ""));
        // Ensures the packaged JNI binary can be loaded and its exported methods
        // resolve on this API/ABI, including API 21. Keep native workers stopped.
        if (android.os.Build.VERSION.SDK_INT >= 24) {
            BeamEasyTierNative.stop();
            if (new JSONObject(BeamEasyTierNative.status(profile.serverIp())).optBoolean("running")) throw new AssertionError("Idle native tunnel");
        }
        context.getSharedPreferences(BeamEasyTierProfile.PREFERENCES, Context.MODE_PRIVATE).edit().clear().commit();
        if (BeamEasyTierService.active()) throw new AssertionError("Unexpected VPN start");
    }
    static void transport(Context context) throws Exception {
        if (android.os.Build.VERSION.SDK_INT < 24) return;
        String invite = invitation(fixture().put("peers", "udp://10.0.2.2:21110 tcp://10.0.2.2:21110"));
        context.getSharedPreferences(BeamEasyTierProfile.PREFERENCES, Context.MODE_PRIVATE).edit().putString("invitation", invite).commit();
        if (android.net.VpnService.prepare(context) != null) throw new AssertionError("Fixture VPN consent was not granted in disposable emulator");
        for (int repeat = 0; repeat < 2; repeat++) {
            android.content.Intent service = new android.content.Intent(context, BeamEasyTierService.class).setAction("io.beam.android.EASYTIER_START");
            try {
                if (android.os.Build.VERSION.SDK_INT >= 26) context.startForegroundService(service); else context.startService(service);
                long deadline = android.os.SystemClock.elapsedRealtime() + 45000;
                while (!BeamEasyTierService.state().optBoolean("ready") || !BeamEasyTierService.state().optBoolean("server_connected")) {
                    if (BeamEasyTierService.state().has("error") || android.os.SystemClock.elapsedRealtime() > deadline) throw new AssertionError("VPN fixture handshake/address failed: " + BeamEasyTierService.state());
                    android.os.SystemClock.sleep(100);
                }
                java.net.InetAddress address = java.net.InetAddress.getByName("10.213.91.1");
                android.net.ConnectivityManager manager = (android.net.ConnectivityManager)context.getSystemService(Context.CONNECTIVITY_SERVICE);
                boolean found = false;
                for (android.net.Network network : manager.getAllNetworks()) {
                    android.net.NetworkCapabilities capabilities = manager.getNetworkCapabilities(network);
                    if (capabilities == null || !capabilities.hasTransport(android.net.NetworkCapabilities.TRANSPORT_VPN)) continue;
                    found = true;
                    android.net.LinkProperties links = manager.getLinkProperties(network);
                    if (links == null) throw new AssertionError("VPN interface properties unavailable");
                    java.net.NetworkInterface adapter = java.net.NetworkInterface.getByName(links.getInterfaceName());
                    if (adapter == null || adapter.getMTU()!=1360) throw new AssertionError("VPN kernel MTU, reported=" + links.getMtu());
                    for (android.net.RouteInfo route : links.getRoutes()) if (route.isDefaultRoute()) throw new AssertionError("Beam VPN must not install a default IPv4/IPv6 route");
                }
                if (!found) throw new AssertionError("Beam VPN interface absent");
                try (java.net.Socket tcp = new java.net.Socket()) {
                    tcp.connect(new java.net.InetSocketAddress(address, 21111), 5000); tcp.setSoTimeout(5000);
                    byte[] sent = new byte[65536]; for (int i = 0; i < sent.length; i++) sent[i] = (byte) i;
                    tcp.getOutputStream().write(sent);
                    byte[] received = new byte[sent.length]; int offset = 0;
                    try {
                        while (offset < received.length) {
                            int count = tcp.getInputStream().read(received, offset, received.length-offset);
                            if (count < 0) throw new AssertionError("TCP echo closed early");
                            offset += count;
                        }
                    } catch (java.net.SocketTimeoutException timeout) {
                        throw new AssertionError("TCP echo stalled at " + offset + "/" + sent.length + " bytes; " + BeamEasyTierService.state(), timeout);
                    }
                    if (!java.util.Arrays.equals(sent, received)) throw new AssertionError("Encrypted tunnel TCP echo differed");
                }
                System.out.println("PASS: EasyTier encrypted TCP data, run " + repeat);
                try (java.net.DatagramSocket udp = new java.net.DatagramSocket()) {
                    udp.setSoTimeout(5000);
                    for (int i = 0; i < 64; i++) {
                        byte[] sent = new byte[1200]; java.util.Arrays.fill(sent, (byte) i);
                        udp.send(new java.net.DatagramPacket(sent, sent.length, address, 21112));
                        byte[] received = new byte[1200]; java.net.DatagramPacket packet = new java.net.DatagramPacket(received, received.length); udp.receive(packet);
                        if (packet.getLength() != sent.length || !java.util.Arrays.equals(sent, received)) throw new AssertionError("Encrypted tunnel UDP echo differed");
                    }
                }
                System.out.println("PASS: EasyTier encrypted UDP data, run " + repeat);
            } finally {
                BeamEasyTierService.requestStop(context);
                long deadline = android.os.SystemClock.elapsedRealtime() + 10000;
                while (BeamEasyTierService.active() && android.os.SystemClock.elapsedRealtime() < deadline) android.os.SystemClock.sleep(100);
                if (BeamEasyTierService.active() || new JSONObject(BeamEasyTierNative.status("10.213.91.1")).optBoolean("running")) throw new AssertionError("VPN native workers not stopped");
            }
        }
        context.getSharedPreferences(BeamEasyTierProfile.PREFERENCES, Context.MODE_PRIVATE).edit().clear().commit();
        System.out.println("PASS: EasyTier JNI, VPN adapter, encrypted TCP/UDP data, repeated start/stop");
    }
}
