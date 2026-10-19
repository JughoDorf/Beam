package com.limelight.beam;

import org.junit.Test;
import org.w3c.dom.Element;
import java.io.ByteArrayInputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import javax.xml.parsers.DocumentBuilderFactory;
import static org.junit.Assert.*;

public class BeamNetworkFeedbackLoopTest {
    private static final String EPOCH="0123456789abcdef0123456789abcdef";
    private static BeamApi.NetworkState state(boolean ready,boolean supported,String epoch) throws Exception {
        String xml="<root status_code=\"200\"><network_version>1</network_version><network_ready>"+(ready?1:0)+
                "</network_ready><network_supported>"+(supported?1:0)+"</network_supported><network_epoch>"+epoch+"</network_epoch></root>";
        Element root=DocumentBuilderFactory.newInstance().newDocumentBuilder().parse(new ByteArrayInputStream(xml.getBytes(StandardCharsets.UTF_8))).getDocumentElement();
        return new BeamApi.NetworkState(root);
    }
    private static final class Fixture {
        final BeamNetworkStats stats=new BeamNetworkStats();
        final List<String> queries=new ArrayList<>();
        long now=1000;int failures,preparing,status;boolean protocol;
        final BeamNetworkFeedbackLoop loop=new BeamNetworkFeedbackLoop(query->{
            queries.add(query);
            if(protocol)throw new BeamErrors.Protocol();
            if(status!=0)throw new BeamErrors.Status(status);
            if(failures>0) { --failures;if(failures%2==0)throw new IOException("Timeout");throw new BeamErrors.Status(503); }
            if(preparing>0) { --preparing;return state(false,false,""); }
            return state(true,true,EPOCH);
        },stats,()->now);
        Fixture(){stats.enabled=true;}
        void publish(int frames,int lost){stats.publish(frames,lost,frames,1L<<32,now);}
        String last(){return queries.get(queries.size()-1);}
    }
    @Test public void freshWindowsOnlyAndNoStaleMetrics() {
        Fixture f=new Fixture();assertEquals(1000,f.loop.step(false));assertEquals("hello=1",f.last());
        f.now+=1000;f.publish(60,3);f.loop.step(true);
        assertTrue(f.last().contains("&frames=60&lost=3&decode_us=1000&poor=1"));
        f.now+=1000;f.loop.step(false);assertEquals("hello=1",f.last());
        f.now+=1000;f.publish(13,7);f.loop.step(false);assertTrue(f.last().contains("&frames=13&lost=7&"));
        f.now+=1000;f.publish(10,2);f.now+=4000;f.loop.step(false);assertEquals("hello=1",f.last());
        f.now+=1000;f.publish(20,1);f.loop.step(false);assertTrue(f.last().contains("&frames=20&lost=1&"));
    }
    @Test public void sixFailuresRecoverWithoutReplayingAnAmbiguousDelta() {
        Fixture f=new Fixture();f.loop.step(false);f.failures=6;f.now+=1000;f.publish(30,30);
        int[] delays={1000,2000,4000,8000,8000,8000};
        for(int i=0;i<delays.length;i++) {
            assertEquals(delays[i],f.loop.step(false));
            if(i>0)assertEquals("hello=1",f.last());
            f.now+=delays[i];
        }
        assertEquals(1000,f.loop.step(false));assertEquals("hello=1",f.last());
        f.now+=1000;f.publish(13,7);f.loop.step(false);assertTrue(f.last().contains("&frames=13&lost=7&"));
        f.failures=1;assertEquals(1000,f.loop.step(false));
    }
    @Test public void persistentOutageStaysBoundedAndRecoveryCanStillRun() {
        Fixture f=new Fixture();f.failures=100;
        for(int i=0;i<100;i++){int delay=f.loop.step(false);assertTrue(delay>=1000 && delay<=8000);f.now+=delay;}
        assertEquals(1000,f.loop.step(false));
    }
    @Test public void slowPreparationRecoversAfterTheOriginalLimit() {
        Fixture f=new Fixture();f.preparing=17;
        for(int i=0;i<17;i++){int delay=f.loop.step(false);assertTrue(delay>0);assertEquals("hello=1",f.last());f.now+=delay;}
        assertEquals(1000,f.loop.step(false));f.now+=1000;f.publish(60,0);f.loop.step(false);
        assertTrue(f.last().contains("&frames=60&lost=0&"));
    }
    @Test public void authorizationAndProtocolFailuresStopWithoutAnotherRequest() {
        for(int status:new int[]{400,401,403,404,409}){
            Fixture f=new Fixture();f.status=status;assertEquals(0,f.loop.step(false));
            assertEquals(0,f.loop.step(false));assertEquals(1,f.queries.size());
        }
        Fixture f=new Fixture();f.protocol=true;assertEquals(0,f.loop.step(false));
        assertEquals(0,f.loop.step(false));assertEquals(1,f.queries.size());
    }
    @Test public void badEpochOrUnsupportedEncoderIsTerminal() {
        for(String epoch:new String[]{"", "not-an-epoch", EPOCH}) {
            BeamNetworkStats stats=new BeamNetworkStats();
            BeamNetworkFeedbackLoop loop=new BeamNetworkFeedbackLoop(query->state(true,!EPOCH.equals(epoch),epoch),stats,()->1000);
            assertEquals(0,loop.step(false));assertEquals(0,loop.step(false));
        }
    }
    @Test public void unknownProtocolIsTypedAndTerminal() throws Exception {
        String xml="<root status_code=\"200\"><network_version>2</network_version></root>";
        Element root=DocumentBuilderFactory.newInstance().newDocumentBuilder().parse(new ByteArrayInputStream(xml.getBytes(StandardCharsets.UTF_8))).getDocumentElement();
        assertThrows(BeamErrors.Protocol.class,()->new BeamApi.NetworkState(root));
    }
}
