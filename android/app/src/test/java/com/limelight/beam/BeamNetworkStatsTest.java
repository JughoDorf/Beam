package com.limelight.beam;
import org.junit.Test;
import static org.junit.Assert.*;

public class BeamNetworkStatsTest {
    @Test public void disabledHasNoPublication() {
        BeamNetworkStats stats=new BeamNetworkStats();
        stats.publish(60,2,120,12L<<32,1000);
        assertEquals(0,stats.snapshot().at);
    }
    @Test public void immutableCumulativeSnapshotsAndDecodeMean() {
        BeamNetworkStats stats=new BeamNetworkStats();stats.enabled=true;
        stats.publish(60,2,120,12L<<32,1000);
        BeamNetworkStats.Snapshot first=stats.snapshot();
        assertEquals(60,first.received);assertEquals(2,first.lost);
        assertEquals(2000,first.decodeUs);assertEquals(12,first.rttMs);
        stats.publish(30,1,90,25L<<32,2000);
        assertEquals(60,first.received);assertEquals(90,stats.snapshot().received);
        assertEquals(3,stats.snapshot().lost);assertEquals(3000,stats.snapshot().decodeUs);
        stats.enabled=false;stats.publish(999,999,1,0,3000);
        assertEquals(2000,stats.snapshot().at);
    }
    @Test public void unknownRttIdleAndBounds() {
        BeamNetworkStats stats=new BeamNetworkStats();stats.enabled=true;
        stats.publish(-1,-1,-100,-1,1000);
        assertEquals(0,stats.snapshot().received);assertEquals(0,stats.snapshot().lost);
        assertEquals(0,stats.snapshot().decodeUs);assertEquals(0,stats.snapshot().rttMs);
        stats.publish(1,0,2000,20000L<<32,2000);
        assertEquals(1000000,stats.snapshot().decodeUs);assertEquals(10000,stats.snapshot().rttMs);
    }
}
