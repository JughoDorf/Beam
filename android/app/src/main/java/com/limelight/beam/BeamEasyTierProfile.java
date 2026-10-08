package com.limelight.beam;

import android.content.Context;
import android.util.Base64;
import org.json.JSONObject;
import java.util.LinkedHashSet;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/** Same v1 invitation as Windows; import never generates a different key or pool. */
public final class BeamEasyTierProfile {
    static final String PREFERENCES = "beam_easytier";
    private static final String PREFIX = "beam-easytier:v1:";
    private static final Pattern PEER = Pattern.compile("^(udp|tcp)://([A-Za-z0-9][A-Za-z0-9.-]{0,252}|\\[[0-9A-Fa-f:]{2,45}\\]):([0-9]{1,5})$");
    public final String network, secret, subnet, peers;
    public final int port;
    public final boolean directOnly;

    public BeamEasyTierProfile(String invitation) throws Exception {
        invitation = invitation.trim();
        if (invitation.length() > 4096 || !invitation.startsWith(PREFIX)) throw new IllegalArgumentException();
        String encoded = invitation.substring(PREFIX.length());
        if (!encoded.matches("[A-Za-z0-9_-]+={0,2}")) throw new IllegalArgumentException();
        JSONObject json = new JSONObject(new String(Base64.decode(encoded, Base64.URL_SAFE | Base64.NO_WRAP), java.nio.charset.StandardCharsets.UTF_8));
        if (json.length() != 7 || !(json.get("version") instanceof Number) || json.getDouble("version") != 1 ||
                !(json.get("port") instanceof Number) || !(json.get("direct_only") instanceof Boolean)) throw new IllegalArgumentException();
        network = json.getString("network"); secret = json.getString("secret"); subnet = json.getString("subnet");
        if (!network.matches("beam-[a-f0-9]{32}") || !secret.matches("[a-f0-9]{64}") ||
                !subnet.matches("10\\.[0-9]{1,3}\\.[0-9]{1,3}\\.0")) throw new IllegalArgumentException();
        String[] octets = subnet.split("\\.");
        if (Integer.parseInt(octets[1]) > 255 || Integer.parseInt(octets[2]) > 255) throw new IllegalArgumentException();
        port = json.getInt("port");
        if (json.getDouble("port") != port || port < 1024 || port > 65514) throw new IllegalArgumentException();
        directOnly = json.getBoolean("direct_only");
        String text = json.getString("peers").trim();
        if (text.length() > 2048 || text.isEmpty()) throw new IllegalArgumentException();
        String[] addresses = text.split("\\s+");
        if (addresses.length > 8) throw new IllegalArgumentException();
        LinkedHashSet<String> normalized = new LinkedHashSet<>();
        for (String uri : addresses) {
            Matcher match = PEER.matcher(uri);
            if (!match.matches() || Integer.parseInt(match.group(3)) < 1 || Integer.parseInt(match.group(3)) > 65535) throw new IllegalArgumentException();
            normalized.add(uri);
        }
        peers = String.join(" ", normalized);
    }
    public String serverIp() { return subnet.substring(0, subnet.length() - 1) + "1"; }
    public String serverAddress() { return serverIp() + ":" + port; }
    public boolean validClientIp(String ip) {
        String prefix = subnet.substring(0, subnet.length() - 1);
        if (ip == null || !ip.startsWith(prefix)) return false;
        String tail = ip.substring(prefix.length());
        if (!tail.matches("[0-9]{1,3}")) return false;
        int host = Integer.parseInt(tail);
        return host >= 2 && host <= 254;
    }
    String toml() {
        StringBuilder config = new StringBuilder("instance_name = \"Beam\"\nipv4 = \"").append(subnet).append("/24\"\ndhcp = true\nlisteners = [\"udp://0.0.0.0:0\"]\n[network_identity]\nnetwork_name = \"").append(network)
                .append("\"\nnetwork_secret = \"").append(secret).append("\"\n");
        for (String peer : peers.split(" ")) config.append("[[peer]]\nuri = \"").append(peer).append("\"\n");
        return config.append("[flags]\nenable_encryption = true\ndefault_protocol = \"udp\"\nmtu = 1380\nmulti_thread = true\nmulti_thread_count = 2\nbind_device = false\nrelay_network_whitelist = \"\"\naccept_dns = false\nenable_exit_node = false\nenable_kcp_proxy = false\nenable_quic_proxy = false\nenable_udp_broadcast_relay = false\ndisable_upnp = true\np2p_only = ").append(directOnly).append('\n').toString();
    }
    static BeamEasyTierProfile load(Context context) throws Exception {
        return new BeamEasyTierProfile(context.getSharedPreferences(PREFERENCES, Context.MODE_PRIVATE).getString("invitation", ""));
    }
}
