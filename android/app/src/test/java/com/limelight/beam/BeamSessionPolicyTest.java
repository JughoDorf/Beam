package com.limelight.beam;
import org.junit.Test;
import static org.junit.Assert.*;
public class BeamSessionPolicyTest {
    @Test public void viewerCannotGainControlEvenWithStaleAcknowledgement() {
        BeamSessionPolicy viewer=new BeamSessionPolicy(false,false); assertTrue(viewer.blocked());
        viewer.acknowledged(false); viewer.menu(false); assertTrue(viewer.blocked()); assertTrue(viewer.viewOnly());
    }
    @Test public void controllerResumesOnlyAfterAcknowledgementAndClosingMenu() {
        BeamSessionPolicy policy=new BeamSessionPolicy(true,true); policy.menu(true); policy.changing();
        policy.menu(false); assertTrue(policy.blocked()); policy.acknowledged(false); assertFalse(policy.blocked());
        policy.menu(true); assertTrue(policy.blocked()); policy.menu(false); assertFalse(policy.blocked());
    }
    @Test public void failedModeChangeKeepsInputBlocked() {
        BeamSessionPolicy policy=new BeamSessionPolicy(true,false); policy.changing(); policy.failed(); assertTrue(policy.blocked());
    }
    @Test public void malformedCryptoParametersAreRejectedBeforeDerivation() throws Exception {
        for(int iterations:new int[]{0,999,1000001}) {try{BeamCrypto.passwordKey("password".toCharArray(),new byte[16],iterations);fail();}catch(java.io.IOException expected){}}
        try{BeamCrypto.unhex("xz");fail();}catch(java.io.IOException expected){}
    }
}
