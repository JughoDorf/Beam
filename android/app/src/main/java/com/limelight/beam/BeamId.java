package com.limelight.beam;

import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Beam ID: a nine-digit address of a computer. The EasyTier network name, key and
 * subnet are derived from it exactly as on Windows (common/easytier/runtime_windows.h),
 * so a device that knows only the ID joins the host's network. The ID is not a secret:
 * Beam sign-in, the host's filter and stream encryption protect the computer.
 */
public final class BeamId {
    /** Default Beam server base port; an ID names the port only when it differs. */
    public static final int DEFAULT_PORT = 49000;
    private static final Pattern TYPED = Pattern.compile("^\\s*([1-9][0-9]{2})[ -]?([0-9]{3})[ -]?([0-9]{3})(?::([0-9]{1,5}))?\\s*$");
    private static final Pattern PEER = Pattern.compile("^(udp|tcp)://([A-Za-z0-9][A-Za-z0-9.-]{0,252}|\\[[0-9A-Fa-f:]{2,45}\\]):([0-9]{1,5})$");
    /** Built-in common nodes; the same list and order as common/easytier/nodes.h. */
    static final String[] FALLBACK_NODES = {
            "tcp://easytier.weiai.org.cn:11010", "tcp://225284.xyz:11010", "tcp://us01.225284.xyz:11010",
            "udp://us01.225284.xyz:11010", "tcp://easytier-us.slarker.me:11010", "tcp://dreamlife.indevs.in:11010"};
    static final int CATALOG_LIMIT = 256, CATALOG_BYTES = 65536, ACTIVE_NODES = 8;

    public final String digits;
    public final int port;
    public final String network, secret, subnet;

    private BeamId(String digits, int port) {
        this.digits = digits; this.port = port;
        byte[] name = sha256("beam-id-network-v1:" + digits), key = sha256("beam-id-secret-v1:" + digits);
        network = "beam-" + BeamCrypto.hex(java.util.Arrays.copyOf(name, 16));
        secret = BeamCrypto.hex(key);
        // Same 10.160-239.x.0/24 range as invitation networks.
        subnet = "10." + (160 + (name[16] & 0xff) % 80) + "." + (name[17] & 0xff) + ".0";
    }

    /** A typed ID, or null for anything else (addresses, host names, malformed IDs). */
    public static BeamId parse(String text) {
        if (text == null || text.length() >= 64) return null;
        Matcher match = TYPED.matcher(text);
        if (!match.matches()) return null;
        int port = DEFAULT_PORT;
        if (match.group(4) != null) {
            port = Integer.parseInt(match.group(4));
            if (port < 1024 || port > 65514) return null;
        }
        return new BeamId(match.group(1) + match.group(2) + match.group(3), port);
    }

    /** Three groups of digits, plus the port when it is not the default. */
    public String formatted() {
        String text = digits.substring(0, 3) + " " + digits.substring(3, 6) + " " + digits.substring(6);
        return port == DEFAULT_PORT ? text : text + ":" + port;
    }
    public String serverIp() { return subnet.substring(0, subnet.length() - 1) + "1"; }
    public String serverAddress() { return serverIp() + ":" + port; }

    private static byte[] sha256(String text) {
        try { return MessageDigest.getInstance("SHA-256").digest(text.getBytes(StandardCharsets.UTF_8)); }
        catch (java.security.NoSuchAlgorithmException impossible) { throw new AssertionError(impossible); }
    }

    /** Validates a downloaded public node catalog; returns its unique entries in order. */
    static List<String> catalog(String text) {
        if (text == null || text.length() > CATALOG_BYTES) throw new IllegalArgumentException("Catalog too large");
        LinkedHashSet<String> unique = new LinkedHashSet<>();
        int count = 0;
        for (String uri : text.trim().split("\\s+")) {
            if (uri.isEmpty()) continue;
            if (++count > CATALOG_LIMIT) throw new IllegalArgumentException("Too many nodes");
            Matcher match = PEER.matcher(uri);
            if (!match.matches()) throw new IllegalArgumentException("Use udp://host:port or tcp://host:port");
            int port = Integer.parseInt(match.group(3));
            if (port < 1 || port > 65535) throw new IllegalArgumentException("Invalid port");
            String host = match.group(2).toLowerCase(Locale.ROOT);
            // Public catalogs may not introduce local-only destinations.
            if (!host.contains(".") || host.equals("localhost") || host.endsWith(".local") || host.matches("^[0-9.]+$") || host.endsWith("."))
                throw new IllegalArgumentException("Expected a public hostname");
            for (String label : host.split("\\.", -1))
                if (label.isEmpty() || label.length() > 63 || label.startsWith("-") || label.endsWith("-"))
                    throw new IllegalArgumentException("Invalid public hostname");
            unique.add(match.group(1) + "://" + host + ":" + match.group(3));
        }
        if (unique.isEmpty()) throw new IllegalArgumentException("Empty public node catalog");
        return new ArrayList<>(unique);
    }

    private static String hostOf(String uri) { return uri.substring(uri.indexOf("://") + 3, uri.lastIndexOf(':')); }

    /**
     * The ordered shortlist both sides use (common/easytier/nodes.h node_candidates):
     * up to two new hosts from the catalog, then every built-in node.
     */
    static List<String> candidates(String catalog) {
        List<String> result = new ArrayList<>(), hosts = new ArrayList<>();
        for (String uri : FALLBACK_NODES) hosts.add(hostOf(uri));
        if (catalog != null) {
            for (String uri : catalog(catalog)) {
                if (result.size() == ACTIVE_NODES - FALLBACK_NODES.length) break;
                String host = hostOf(uri);
                if (hosts.contains(host)) continue;
                result.add(uri); hosts.add(host);
            }
        }
        for (String uri : FALLBACK_NODES) result.add(uri);
        return result;
    }
}
