package com.limelight.beam;

import android.content.Context;
import com.limelight.nvstream.NvConnection;
import com.limelight.nvstream.StreamConfiguration;
import com.limelight.nvstream.http.ComputerDetails;
import com.limelight.nvstream.http.LimelightCryptoProvider;
import com.limelight.nvstream.input.KeyboardPacket;
import com.limelight.nvstream.jni.MoonBridge;
import java.security.cert.X509Certificate;
import java.util.HashMap;
import java.util.HashSet;
import java.util.Map;
import java.util.Set;

/** Input-only wrapper. Video, audio, networking and decoder calls remain inherited. */
public final class BeamConnection extends NvConnection {
    private boolean blocked;
    private boolean gamepadBlocked = true;
    private final Set<Short> keys = new HashSet<>();
    private final Set<Byte> buttons = new HashSet<>();
    private final Map<Short, Short> controllers = new HashMap<>();
    private final Set<Byte> controllerTouches = new HashSet<>();
    private boolean touched, penned;
    public BeamConnection(Context context, ComputerDetails.AddressTuple address, int httpsPort, String id,
                          StreamConfiguration config, LimelightCryptoProvider crypto, X509Certificate cert, boolean blocked) {
        super(context, address, httpsPort, id, config, crypto, cert); this.blocked = blocked;
    }
    public synchronized void blockInput(boolean value) {
        if (value && !blocked) {
            for (short key : keys) super.sendKeyboardInput(key, KeyboardPacket.KEY_UP, (byte) 0, (byte) 0);
            for (byte button : buttons) super.sendMouseButtonUp(button);
            if (touched) super.sendTouchEvent(MoonBridge.LI_TOUCH_EVENT_CANCEL_ALL, 0, 0, 0, 0, 0, 0, (short)0);
            if (penned) super.sendPenEvent(MoonBridge.LI_TOUCH_EVENT_CANCEL_ALL, (byte)0, (byte)0, 0, 0, 0, 0, 0, (short)0, (byte)0);
            keys.clear(); buttons.clear(); touched = penned = false;
        }
        blocked = value;
    }
    public synchronized void blockGamepad(boolean value) {
        if (value && !gamepadBlocked) {
            for (Map.Entry<Short, Short> controller : controllers.entrySet()) super.sendControllerInput(controller.getKey(), controller.getValue(), 0, (byte)0, (byte)0, (short)0, (short)0, (short)0, (short)0);
            for (byte controller : controllerTouches) super.sendControllerTouchEvent(controller, MoonBridge.LI_TOUCH_EVENT_CANCEL_ALL, 0, 0, 0, 0);
            controllers.clear(); controllerTouches.clear();
        }
        gamepadBlocked = value;
    }
    @Override public synchronized int sendControllerArrivalEvent(byte number, short mask, byte type, int flags, short capabilities) {
        return gamepadBlocked ? 0 : super.sendControllerArrivalEvent(number,mask,type,flags,capabilities);
    }
    @Override public synchronized void sendControllerBatteryEvent(byte number, byte state, byte percentage) {
        if (!gamepadBlocked) super.sendControllerBatteryEvent(number,state,percentage);
    }
    @Override public synchronized void sendMouseMove(short x, short y) { if (!blocked) super.sendMouseMove(x,y); }
    @Override public synchronized void sendMousePosition(short x, short y, short w, short h) { if (!blocked) super.sendMousePosition(x,y,w,h); }
    @Override public synchronized void sendMouseMoveAsMousePosition(short x, short y, short w, short h) { if (!blocked) super.sendMouseMoveAsMousePosition(x,y,w,h); }
    @Override public synchronized void sendMouseButtonDown(byte button) { if (!blocked) { buttons.add(button); super.sendMouseButtonDown(button); } }
    @Override public synchronized void sendMouseButtonUp(byte button) { if (!blocked) { buttons.remove(button); super.sendMouseButtonUp(button); } }
    @Override public synchronized void sendKeyboardInput(short key, byte direction, byte modifier, byte flags) {
        if (!blocked) { if (direction == KeyboardPacket.KEY_DOWN) keys.add(key); else keys.remove(key); super.sendKeyboardInput(key,direction,modifier,flags); }
    }
    @Override public synchronized void sendControllerInput(short number, short mask, int flags, byte lt, byte rt, short lx, short ly, short rx, short ry) {
        if (!gamepadBlocked) { controllers.put(number, mask); super.sendControllerInput(number,mask,flags,lt,rt,lx,ly,rx,ry); }
    }
    @Override public synchronized void sendMouseScroll(byte amount) { if (!blocked) super.sendMouseScroll(amount); }
    @Override public synchronized void sendMouseHScroll(byte amount) { if (!blocked) super.sendMouseHScroll(amount); }
    @Override public synchronized void sendMouseHighResScroll(short amount) { if (!blocked) super.sendMouseHighResScroll(amount); }
    @Override public synchronized void sendMouseHighResHScroll(short amount) { if (!blocked) super.sendMouseHighResHScroll(amount); }
    @Override public synchronized void sendUtf8Text(String text) { if (!blocked) super.sendUtf8Text(text); }
    @Override public synchronized int sendTouchEvent(byte type,int id,float x,float y,float p,float major,float minor,short rotation) {
        if (blocked) return 0; touched = true; return super.sendTouchEvent(type,id,x,y,p,major,minor,rotation);
    }
    @Override public synchronized int sendPenEvent(byte type,byte tool,byte buttons,float x,float y,float p,float major,float minor,short rotation,byte tilt) {
        if (blocked) return 0; penned = true; return super.sendPenEvent(type,tool,buttons,x,y,p,major,minor,rotation,tilt);
    }
    @Override public synchronized int sendControllerTouchEvent(byte controller,byte type,int id,float x,float y,float pressure) {
        if (gamepadBlocked) return 0; controllerTouches.add(controller); return super.sendControllerTouchEvent(controller,type,id,x,y,pressure);
    }
    @Override public synchronized int sendControllerMotionEvent(byte controller,byte type,float x,float y,float z) {
        return gamepadBlocked ? 0 : super.sendControllerMotionEvent(controller,type,x,y,z);
    }
}
