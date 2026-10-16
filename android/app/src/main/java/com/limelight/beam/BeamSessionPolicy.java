package com.limelight.beam;

/** Control is restored only after the server acknowledges the change. */
public final class BeamSessionPolicy {
    private final boolean canControl, canGamepad;
    private boolean viewOnly, menuOpen, pending;
    public BeamSessionPolicy(boolean canControl, boolean viewOnly) {
        this(canControl, viewOnly, canControl);
    }
    public BeamSessionPolicy(boolean canControl, boolean viewOnly, boolean canGamepad) {
        this.canControl = canControl; this.canGamepad = canGamepad; this.viewOnly = !canControl || viewOnly;
    }
    public boolean canControl() { return canControl; }
    public boolean viewOnly() { return viewOnly; }
    public boolean blocked() { return !canControl || viewOnly || menuOpen || pending; }
    public boolean gamepadBlocked() { return !canGamepad || menuOpen || pending; }
    public void menu(boolean open) { menuOpen = open; }
    public boolean changingMode() { return pending; }
    public void changing() { pending = true; }
    public void acknowledged(boolean viewOnly) { this.viewOnly = !canControl || viewOnly; pending = false; }
    public void failed() { viewOnly = true; pending = false; }
}
