package com.limelight.beam;

/**
 * Prints the EasyTier configuration Beam Android builds for a Beam ID; used by
 * common/easytier/test_id_network.py --client-command to run Android client configs
 * against a host configured by the Windows code. Usage: BeamIdToml <id[:port]> <peers>
 */
public final class BeamIdToml {
    public static void main(String[] args) {
        BeamId id = BeamId.parse(args[0]);
        if (id == null) throw new IllegalArgumentException("Invalid Beam ID");
        System.out.print(new BeamEasyTierProfile(id, args[1]).toml());
    }
}
