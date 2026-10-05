package com.limelight.beam;

import com.limelight.nvstream.http.ComputerDetails;
import org.junit.Test;
import static org.junit.Assert.*;

public final class BeamHostIdentityTest {
    private static final String MAC = "aa:bb:cc:dd:ee:02";
    private static ComputerDetails.AddressTuple[] endpoint(String ip, int port) {
        return new ComputerDetails.AddressTuple[]{new ComputerDetails.AddressTuple(ip, port)};
    }
    @Test public void sameHardwareAtLocalOrVpnEndpointMatches() {
        assertTrue(BeamHostIdentity.sameHardware(MAC, MAC.toUpperCase(), endpoint("192.168.100.50", 49000), endpoint("192.168.100.50", 49000)));
        assertTrue(BeamHostIdentity.sameHardware(MAC, MAC, endpoint("100.64.0.10", 49000), endpoint("100.64.0.10", 49000)));
    }
    @Test public void differentHardwareAddressOrPortDoesNotMatch() {
        assertFalse(BeamHostIdentity.sameHardware(MAC, "aa:bb:cc:dd:ee:04", endpoint("10.0.0.1", 49000), endpoint("10.0.0.1", 49000)));
        assertFalse(BeamHostIdentity.sameHardware(MAC, MAC, endpoint("10.0.0.1", 49000), endpoint("10.0.0.2", 49000)));
        assertFalse(BeamHostIdentity.sameHardware(MAC, MAC, endpoint("10.0.0.1", 49000), endpoint("10.0.0.1", 49100)));
    }
    @Test public void invalidUnknownMulticastMacCannotRetireFavorites() {
        for (String mac : new String[]{null, "", "00:00:00:00:00:00", "ff:ff:ff:ff:ff:ff", "ab:bb:cc:dd:ee:02", "broken"}) {
            assertFalse(BeamHostIdentity.sameHardware(mac, mac, endpoint("10.0.0.1", 49000), endpoint("10.0.0.1", 49000)));
        }
    }
    @Test public void freshPinnedLoginRetiresOnlyTheOldOfflineIdentity() throws Exception {
        ComputerDetails old = new ComputerDetails(), current = new ComputerDetails();
        old.uuid = "old"; current.uuid = "new"; old.macAddress = current.macAddress = MAC;
        old.localAddress = current.localAddress = endpoint("10.0.0.1", 49000)[0];
        old.state = ComputerDetails.State.OFFLINE; current.state = ComputerDetails.State.ONLINE;
        current.beamServer = true; current.pairState = com.limelight.nvstream.http.PairingManager.PairState.PAIRED;
        try (java.io.InputStream resource = getClass().getResourceAsStream("/reinstall-server.pem")) {
            current.serverCert = (java.security.cert.X509Certificate) java.security.cert.CertificateFactory.getInstance("X.509").generateCertificate(resource);
        }
        assertTrue(BeamHostIdentity.supersedes(old, current));
        old.state = ComputerDetails.State.ONLINE; assertFalse(BeamHostIdentity.supersedes(old, current));
        old.state = ComputerDetails.State.UNKNOWN; assertFalse(BeamHostIdentity.supersedes(old, current));
        old.state = ComputerDetails.State.OFFLINE; current.beamServer = false; assertFalse(BeamHostIdentity.supersedes(old, current));
        current.beamServer = true; current.serverCert = null; assertFalse(BeamHostIdentity.supersedes(old, current));
    }
    @Test public void unpairedAndOnlineComputersAreNotRetired() {
        ComputerDetails old = new ComputerDetails(), current = new ComputerDetails();
        old.uuid = "old"; current.uuid = "new"; old.macAddress = current.macAddress = MAC;
        old.localAddress = current.localAddress = endpoint("10.0.0.1", 49000)[0];
        old.state = ComputerDetails.State.ONLINE; current.state = ComputerDetails.State.ONLINE; current.beamServer = true;
        assertFalse(BeamHostIdentity.supersedes(old, current));
        old.state = ComputerDetails.State.OFFLINE;
        assertFalse(BeamHostIdentity.supersedes(old, current));
        current.uuid = old.uuid;
        assertFalse(BeamHostIdentity.supersedes(old, current));
    }
}
