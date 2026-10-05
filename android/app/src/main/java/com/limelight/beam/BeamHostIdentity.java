package com.limelight.beam;

import com.limelight.nvstream.http.ComputerDetails;
import com.limelight.nvstream.http.PairingManager;
import java.util.Locale;

/** Retire a reinstalled identity only after a fresh authenticated connection. */
public final class BeamHostIdentity {
    private BeamHostIdentity() {}

    public static boolean sameHardware(String first, String second,
                                       ComputerDetails.AddressTuple[] oldAddresses,
                                       ComputerDetails.AddressTuple[] newAddresses) {
        if (first == null || second == null) return false;
        String mac = first.toLowerCase(Locale.ROOT);
        if (!mac.matches("[0-9a-f]{2}(:[0-9a-f]{2}){5}") || !mac.equals(second.toLowerCase(Locale.ROOT)) ||
                mac.equals("00:00:00:00:00:00") || (Integer.parseInt(mac.substring(0, 2), 16) & 1) != 0) return false;
        for (ComputerDetails.AddressTuple a : oldAddresses) {
            if (a == null) continue;
            for (ComputerDetails.AddressTuple b : newAddresses) if (a.equals(b)) return true;
        }
        return false;
    }

    public static boolean supersedes(ComputerDetails previous, ComputerDetails current) {
        return previous.uuid != null && current.uuid != null && !previous.uuid.equals(current.uuid) &&
                previous.state == ComputerDetails.State.OFFLINE && current.state == ComputerDetails.State.ONLINE &&
                current.beamServer && current.pairState == PairingManager.PairState.PAIRED && current.serverCert != null &&
                sameHardware(previous.macAddress, current.macAddress,
                        new ComputerDetails.AddressTuple[]{previous.localAddress, previous.manualAddress, previous.ipv6Address},
                        new ComputerDetails.AddressTuple[]{current.localAddress, current.manualAddress, current.ipv6Address, current.activeAddress});
    }
}
