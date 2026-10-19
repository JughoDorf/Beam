package com.limelight.beam;

import java.util.function.LongSupplier;

/** State owned by the single feedback worker. No Android/native calls or media queues. */
final class BeamNetworkFeedbackLoop {
    interface Exchange { BeamApi.NetworkState send(String query) throws Exception; }
    private final Exchange exchange;
    private final BeamNetworkStats source;
    private final LongSupplier clock;
    private BeamNetworkStats.Snapshot previous;
    private String epoch="";
    private int errors,preparing;
    private boolean stopped;

    BeamNetworkFeedbackLoop(Exchange exchange,BeamNetworkStats source,LongSupplier clock) {
        this.exchange=exchange;this.source=source;this.clock=clock;previous=source.snapshot();
    }
    private int unavailable() {
        // A lost reply may already have changed the server. Never replay that delta.
        epoch="";errors=Math.min(errors+1,16);
        return 1000 << Math.min(errors-1,3);
    }
    private int stop() { stopped=true;return 0; }
    int step(boolean poor) {
        if(stopped)return 0;
        BeamNetworkStats.Snapshot current=source.snapshot();
        try {
            String query="hello=1";
            boolean fresh=current.at>0 && clock.getAsLong()-current.at<3000;
            if(!epoch.isEmpty() && fresh && current!=previous) {
                long received=Math.min(100000,Math.max(0,current.received-previous.received));
                long lost=Math.min(100000,Math.max(0,current.lost-previous.lost));
                query="epoch="+epoch+"&rtt="+current.rttMs+"&frames="+received+"&lost="+lost+
                        "&decode_us="+current.decodeUs+"&poor="+(poor?1:0);
            }
            BeamApi.NetworkState state=exchange.send(query);
            if(!state.ready) {
                epoch="";preparing=Math.min(preparing+1,15);
                return preparing>=15 ? unavailable() : 1000;
            }
            if(!state.supported || !state.epoch.matches("[a-fA-F0-9]{32}"))return stop();
            epoch=state.epoch;previous=current;errors=preparing=0;
            return 1000;
        } catch(BeamErrors.Protocol e) {
            return stop();
        } catch(BeamErrors.Status e) {
            if(e.code==400 || e.code==401 || e.code==403 || e.code==404 || e.code==409)return stop();
            return unavailable();
        } catch(Exception e) {
            return unavailable();
        }
    }
}
