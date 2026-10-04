package com.limelight.beam;

/** A completion may update UI/account state only in the foreground that started it. */
public final class BeamTaskGate {
    private int generation;
    private boolean foreground;
    public synchronized void open() { foreground = true; generation++; }
    public synchronized void close() { foreground = false; generation++; }
    public synchronized int next() { return ++generation; }
    public synchronized boolean accepts(int token) { return foreground && token == generation; }
}
