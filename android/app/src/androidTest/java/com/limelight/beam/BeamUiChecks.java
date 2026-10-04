package com.limelight.beam;

import android.app.Activity;
import android.app.Instrumentation;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.ActivityInfo;
import android.graphics.Bitmap;
import android.os.Bundle;
import android.os.SystemClock;
import android.preference.PreferenceManager;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import com.limelight.PcView;
import com.limelight.Game;
import com.limelight.R;
import com.limelight.grid.PcGridAdapter;
import com.limelight.nvstream.http.ComputerDetails;
import com.limelight.nvstream.http.PairingManager;
import com.limelight.preferences.PreferenceConfiguration;
import java.io.File;
import java.io.FileOutputStream;
import java.util.concurrent.atomic.AtomicReference;

/** Isolated emulator UI checks; fake PCs use loopback and do not launch streams. */
public final class BeamUiChecks extends Instrumentation {
    private Activity activity;
    private ActivityMonitor homeMonitor;
    @Override public void onCreate(Bundle arguments) { super.onCreate(arguments); start(); }
    @Override public void onStart() {
        Bundle result=new Bundle();
        try {
            profiles(); System.out.println("Beam UI: profiles passed, launching home");
            homeMonitor=addMonitor(PcView.class.getName(),null,false);
            activity=startActivitySync(new Intent(getTargetContext(),PcView.class).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
            for(int i=0;i<100;i++) {
                waitForIdleSync(); AtomicReference<View> controls=new AtomicReference<>();
                onUi(() -> controls.set(activity.findViewById(R.id.beamControls)));
                if(controls.get()!=null && controls.get().isShown() && controls.get().getWidth()>0) break; SystemClock.sleep(100);
            }
            onUi(() -> {
                check(activity.findViewById(R.id.beamControls)!=null,"Home did not initialize");
                try {
                    java.lang.reflect.Field field=PcView.class.getDeclaredField("pcGridAdapter"); field.setAccessible(true); PcGridAdapter adapter=(PcGridAdapter)field.get(activity);
                    adapter.visible(false); adapter.clear();
                    for(int i=0;i<3;i++) {
                        ComputerDetails pc=new ComputerDetails(); pc.uuid="loopback-ui-"+i; pc.name=new String[]{"Pixel / домашний ПК","Компьютер с длинным названием","Не в сети"}[i];
                        pc.state=i==2 ? ComputerDetails.State.OFFLINE : ComputerDetails.State.ONLINE;
                        pc.pairState=i==0 ? PairingManager.PairState.PAIRED : PairingManager.PairState.NOT_PAIRED;
                        pc.activeAddress=new ComputerDetails.AddressTuple("127.0.0.1",47000); pc.beamServer=true; pc.beamUser=i==0 ? "Тестовый пользователь" : null;
                        pc.beamCanControl=true; pc.beamResponseMs=12; adapter.addComputer(new PcView.ComputerObject(pc));
                    }
                    adapter.notifyDataSetChanged(); activity.findViewById(R.id.no_pc_found_layout).setVisibility(View.GONE);
                } catch(Exception e) { throw new AssertionError(e); }
            });
            waitForIdleSync(); waitLayout(false);
            onUi(() -> { bounds(activity.findViewById(R.id.beamControls)); activity.findViewById(R.id.settingsButton).requestFocus(); });
            sendKeyDownUpSync(KeyEvent.KEYCODE_DPAD_RIGHT); waitForIdleSync();
            onUi(() -> check(activity.getCurrentFocus()!=null,"D-pad lost focus"));
            screenshot("home-portrait");
            onUi(() -> activity.setRequestedOrientation(ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE));
            waitForIdleSync(); waitLayout(true);
            onUi(() -> bounds(activity.findViewById(R.id.beamControls))); screenshot("home-landscape");
            AtomicReference<BeamOverlay> overlay=new AtomicReference<>(); AtomicReference<FrameLayout> layer=new AtomicReference<>();
            onUi(() -> {
                activity.getIntent().putExtra(Game.EXTRA_PC_NAME,"Тестовый компьютер");
                FrameLayout parent=new FrameLayout(activity); activity.setContentView(parent); layer.set(parent);
                overlay.set(new BeamOverlay(activity,parent,null,true,false,new BeamOverlay.Actions(){
                    public void inputBlocked(boolean value){} public void menuCapture(boolean value){} public void statistics(){} public void stretch(){}
                    public void keyboard(){} public void disconnect(){} public void reconnect(BeamApi.Screen screen){}
                })); overlay.get().connected(true);
            });
            waitForIdleSync(); SystemClock.sleep(200);
            onUi(() -> { View button=layer.get().getChildAt(0); check(button.getWidth()==button.getHeight(),"Overlay must be square"); check(button.getAlpha()>.4f && button.getAlpha()<.7f,"Overlay opacity"); check(button.getX()>=0 && button.getY()>=0,"Overlay position"); overlay.get().show(); check(overlay.get().blocked(),"Menu must block input"); });
            waitForIdleSync(); waitMenu(overlay.get()); screenshot("session-menu");
            sendKeyDownUpSync(KeyEvent.KEYCODE_BACK); waitForIdleSync();
            onUi(() -> {check(!overlay.get().isMenuOpen(),"Back must close menu");check(!overlay.get().blocked(),"Closing menu restores controller input");overlay.get().close();});
            protocol();
            onUi(() -> activity.finish());
            result.putString("stream","PASS: profiles, native TLS login, OpenSSL repeated connections and pinning, wrong password, certificate validation, clipboard, cards, phone/landscape bounds, D-pad focus, square translucent overlay, menu input isolation");
            finish(Activity.RESULT_OK,result);
        } catch(Throwable error) {
            try { screenshot("failure"); } catch(Exception ignored) {}
            java.io.StringWriter details=new java.io.StringWriter(); error.printStackTrace(new java.io.PrintWriter(details));
            result.putString("stream","FAIL: "+details); finish(Activity.RESULT_CANCELED,result);
        }
    }
    private void onUi(Runnable action) {
        AtomicReference<Throwable> failure=new AtomicReference<>();
        runOnMainSync(() -> {
            try {
                if(homeMonitor!=null && homeMonitor.getLastActivity()!=null) activity=homeMonitor.getLastActivity();
                action.run();
            } catch(Throwable error) { failure.set(error); }
        });
        if(failure.get()!=null) throw new AssertionError("UI check failed",failure.get());
    }
    private void waitLayout(boolean landscape) {
        for(int attempt=0;attempt<200;attempt++) {
            AtomicReference<Boolean> ready=new AtomicReference<>(false);
            onUi(() -> {
                View view=activity.findViewById(R.id.beamControls);
                View decor=activity.getWindow().getDecorView();
                ready.set(view!=null && view.isShown() && view.getWidth()>0 && view.getHeight()>0 &&
                        (landscape ? decor.getWidth()>decor.getHeight() : decor.getHeight()>decor.getWidth()));
            });
            if(ready.get()) return;
            SystemClock.sleep(100); waitForIdleSync();
        }
        throw new AssertionError("Home layout did not become visible");
    }
    private void waitMenu(BeamOverlay overlay) {
        for(int attempt=0;attempt<100;attempt++) {
            AtomicReference<Boolean> ready=new AtomicReference<>(false);
            onUi(() -> {
                try {
                    java.lang.reflect.Field field=BeamOverlay.class.getDeclaredField("dialog"); field.setAccessible(true);
                    android.app.AlertDialog dialog=(android.app.AlertDialog)field.get(overlay);
                    View decor=dialog==null ? null : dialog.getWindow().getDecorView();
                    ready.set(dialog!=null && dialog.isShowing() && decor.isShown() && decor.getWidth()>0 && decor.hasWindowFocus());
                } catch(Exception error) { throw new AssertionError(error); }
            });
            if(ready.get()) return;
            SystemClock.sleep(100);
        }
        throw new AssertionError("Session menu did not become visible");
    }
    private void protocol() throws Exception {
        System.out.println("Beam UI: native OpenSSL repeated TLS connections");
        BeamOpenSslTest.run(new File(getTargetContext().getFilesDir(), "openssl-host.pem").getAbsolutePath(), "10.0.2.2");
        for(int scenario=0;scenario<4;scenario++) {
            BeamApiTest test=new BeamApiTest();
            try {
                System.out.println("Beam UI: native TLS scenario " + scenario); test.setup();
                switch(scenario) {
                    case 0: test.unicodeLoginScreensModeAndClipboard(); break;
                    case 1: test.wrongPasswordCannotCompletePairing(); break;
                    case 2: test.tlsCertificateMustMatchReportedCertificate(); break;
                    case 3: test.rejectOversizedPreviewsAndXmlEntities(); break;
                }
            } finally { test.cleanup(); }
        }
    }
    private void profiles() {
        SharedPreferences original=PreferenceManager.getDefaultSharedPreferences(getTargetContext()); original.edit().putString("list_fps","120").commit();
        BeamProfiles.options(getTargetContext()).edit().putBoolean("work",true).commit();
        android.content.Context work=BeamProfiles.context(getTargetContext()); PreferenceManager.getDefaultSharedPreferences(work).edit().putString("list_fps","30").commit();
        check(PreferenceConfiguration.readPreferences(work).fps==30,"Work profile FPS");
        check(PreferenceConfiguration.readPreferences(getTargetContext()).fps==120,"Full profile must stay independent");
        BeamProfiles.options(getTargetContext()).edit().putBoolean("work",false).commit();
    }
    private void screenshot(String name) throws Exception {
        // Window measurement can precede the compositor's first frame after rotation/dialog creation.
        SystemClock.sleep(1000);
        File directory=new File(getTargetContext().getFilesDir(),"beam-ui"); directory.mkdirs();
        Bitmap bitmap=getUiAutomation().takeScreenshot(); check(bitmap!=null,"Screenshot missing");
        try(FileOutputStream output=new FileOutputStream(new File(directory,name+".png"))) { bitmap.compress(Bitmap.CompressFormat.PNG,100,output); } bitmap.recycle(); System.out.println("Beam UI: captured " + name);
    }
    private static void bounds(View root) {
        check(root.getWidth()>0,"Unmeasured toolbar");
        if(root instanceof ViewGroup) for(int i=0;i<((ViewGroup)root).getChildCount();i++) {
            View child=((ViewGroup)root).getChildAt(i);check(child.getRight()<=root.getWidth()+2,"Toolbar overlaps edge"); bounds(child);
        }
    }
    private static void check(boolean value,String description) {if(!value)throw new AssertionError(description);}
}
