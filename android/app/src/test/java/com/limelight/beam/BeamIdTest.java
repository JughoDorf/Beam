package com.limelight.beam;

import org.junit.Test;
import java.util.Arrays;
import java.util.List;
import static org.junit.Assert.*;

/** Beam ID on Android must derive exactly the network of the Windows host and client. */
public class BeamIdTest {
    @Test public void derivesTheSameNetworkAsWindows() {
        // Reference values of common/easytier/test_runtime_windows.cpp (Python hashlib).
        BeamId id = BeamId.parse("482 913 557");
        assertNotNull(id);
        assertEquals("beam-d371c47eae48888ff9c0d7c0ba6bab5a", id.network);
        assertEquals("468df3c90119d28c62f430c85d4862ebad9e322eab3dada762841ad0ea2d60f3", id.secret);
        assertEquals("10.200.122.0", id.subnet);
        assertEquals("10.200.122.1:49000", id.serverAddress());
        assertEquals("482 913 557", id.formatted());
        BeamId other = BeamId.parse("482913558");
        assertNotEquals(id.network, other.network); assertNotEquals(id.secret, other.secret);
    }
    @Test public void acceptsOnlyTypedIds() {
        for (String text : new String[]{"482-913-557", " 482913557 ", "482 913557"}) assertEquals("482913557", BeamId.parse(text).digits);
        BeamId port = BeamId.parse("482913557:47000");
        assertEquals(47000, port.port); assertEquals("482 913 557:47000", port.formatted()); assertEquals("10.200.122.1:47000", port.serverAddress());
        for (String text : new String[]{null, "", "082 913 557", "48291355", "4829135570", "192.168.1.10", "10.200.122.1:49000",
                "beam.local", "482913557:80", "482913557:99999", "482 913 557\nsecret=x", "482 913 557:"})
            assertNull(text, BeamId.parse(text));
    }
    @Test public void sharesTheHostsCandidateNodes() {
        // Same cases as common/easytier/test_nodes.cpp.
        assertEquals(Arrays.asList(BeamId.FALLBACK_NODES), BeamId.candidates(null));
        List<String> combined = BeamId.candidates("tcp://new.example:11010");
        assertEquals(7, combined.size()); assertEquals("tcp://new.example:11010", combined.get(0));
        String defaults = String.join("\n", BeamId.FALLBACK_NODES);
        assertEquals(6, BeamId.candidates(defaults).size());
        StringBuilder full = new StringBuilder();
        for (int i = 0; i < 8; i++) full.append("tcp://node").append(i).append(".example:11010 ");
        List<String> reserved = BeamId.candidates(full.toString());
        assertEquals(8, reserved.size()); assertTrue(reserved.containsAll(Arrays.asList(BeamId.FALLBACK_NODES)));
        assertEquals(BeamId.candidates(defaults + "\n" + full), BeamId.candidates(full + "\n" + defaults));
        assertEquals("tcp://node0.example:11010", BeamId.candidates(defaults + "\n" + full).get(0));
        // Repeated protocols of one new host cannot crowd out independent backups.
        List<String> diverse = BeamId.candidates("tcp://new.example:11010 udp://new.example:11010 tcp://new.example:11011 " + full);
        assertEquals(8, diverse.size()); assertEquals("tcp://node0.example:11010", diverse.get(1));
        assertEquals(Arrays.asList("tcp://node.example:11010"), BeamId.catalog("tcp://NODE.example:11010 tcp://node.example:11010"));
    }
    @Test public void rejectsUnsafeCatalogs() {
        StringBuilder large = new StringBuilder();
        for (int i = 0; i < 256; i++) large.append("tcp://node").append(i).append(".example:11010 ");
        assertEquals(256, BeamId.catalog(large.toString()).size());
        for (String bad : new String[]{"", "tcp://localhost:11010", "udp://router.local:11010", "tcp://10.0.0.1:11010",
                "https://node.example:11010", "tcp://node.example:0", "tcp://node.example:11010\nsecret=bad",
                "tcp://node..example:11010", "tcp://node.-example:11010", "tcp://node.example.:11010",
                large + "tcp://overflow.example:11010", new String(new char[BeamId.CATALOG_BYTES + 1]).replace('\0', 'x')}) {
            try { BeamId.catalog(bad); fail(bad.length() > 80 ? "oversized catalog" : bad); } catch (IllegalArgumentException expected) {}
        }
    }
    @Test public void idProfileHidesTheDeviceAndFiltersInbound() {
        BeamEasyTierProfile profile = new BeamEasyTierProfile(BeamId.parse("482 913 557"), "tcp://node.example:11010 udp://other.example:11010");
        String toml = profile.toml();
        for (String flag : new String[]{"disable_p2p = false", "lazy_p2p = false", "need_p2p = true", "latency_first = false", "p2p_only = false"})
            assertTrue(flag, toml.contains(flag));
        assertEquals("10.200.122.1:49000", profile.serverAddress());
        assertTrue(toml.contains("ipv4 = \"10.200.122.0/24\"\ndhcp = true\n"));
        assertTrue(toml.contains("hostname = \"Beam-Client\"\n[network_identity]\nnetwork_name = \"beam-d371c47eae48888ff9c0d7c0ba6bab5a\"\n"));
        assertTrue(toml.contains("[[peer]]\nuri = \"tcp://node.example:11010\"\n[[peer]]\nuri = \"udp://other.example:11010\"\n"));
        // Default Drop: replies to Beam's own connections pass, nobody may connect to the device.
        assertTrue(toml.endsWith("[[acl.acl_v1.chains]]\nname = \"beam_client\"\nchain_type = 1\nenabled = true\ndefault_action = 2\n"));
        assertTrue(toml.indexOf("[[acl.acl_v1.chains]]") > toml.indexOf("p2p_only = false"));
        assertFalse(toml.contains("source_ips") || toml.contains("ports ="));
        try { new BeamEasyTierProfile(BeamId.parse("482 913 557"), "tcp://node.example:11010\nsecret=x"); fail(); }
        catch (IllegalArgumentException expected) {}
    }
}
