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
            activity=launch(PcView.class, new Intent(getTargetContext(),PcView.class));
            for(int i=0;i<100;i++) {
                settle(); AtomicReference<View> controls=new AtomicReference<>();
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
            boolean tv = getTargetContext().getPackageManager().hasSystemFeature(android.content.pm.PackageManager.FEATURE_LEANBACK);
            settle(); waitLayout(tv);
            onUi(() -> { bounds(activity.findViewById(R.id.beamControls)); activity.findViewById(R.id.settingsButton).requestFocus(); });
            sendKeyDownUpSync(KeyEvent.KEYCODE_DPAD_RIGHT); settle();
            onUi(() -> check(activity.getCurrentFocus()!=null,"D-pad lost focus"));
            screenshot("home-portrait");
            if (!tv) onUi(() -> activity.setRequestedOrientation(ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE));
            settle(); waitLayout(true);
            onUi(() -> {
                bounds(activity.findViewById(R.id.beamControls));
                check("ru".equals(activity.getResources().getConfiguration().locale.getLanguage()), "Selected language must survive rotation");
            }); screenshot("home-landscape");
            BeamEasyTierChecks.run(getTargetContext());
            BeamEasyTierChecks.transport(getTargetContext());
            internetSettings();
            pcSettings();
            // Returning from settings can still deliver the phone's portrait-to-landscape
            // configuration callback. Wait for it before replacing the home with our test layer.
            settle(); waitLayout(true);
            AtomicReference<BeamOverlay> overlay=new AtomicReference<>(); AtomicReference<FrameLayout> layer=new AtomicReference<>();
            java.util.concurrent.atomic.AtomicBoolean sound=new java.util.concurrent.atomic.AtomicBoolean(true), keyboard=new java.util.concurrent.atomic.AtomicBoolean();
            java.util.concurrent.atomic.AtomicBoolean inputGate=new java.util.concurrent.atomic.AtomicBoolean(), gamepadGate=new java.util.concurrent.atomic.AtomicBoolean();
            onUi(() -> {
                activity.getIntent().putExtra(Game.EXTRA_PC_NAME,"Тестовый компьютер");
                FrameLayout parent=new FrameLayout(activity); parent.setBackgroundColor(android.graphics.Color.rgb(13,17,24));
                // Keep PcView's fragment container alive for deferred lifecycle transactions.
                // Game also adds the overlay above its existing content rather than replacing it.
                ((ViewGroup)activity.findViewById(android.R.id.content)).addView(parent,new FrameLayout.LayoutParams(-1,-1)); layer.set(parent);
                overlay.set(new BeamOverlay(activity,parent,null,true,false,new BeamOverlay.Actions(){
                    public void inputBlocked(boolean value, boolean gamepadValue){ inputGate.set(value); gamepadGate.set(gamepadValue); }
                    public void menuCapture(boolean value){} public void statistics(){} public void stretch(){}
                    public void keyboard(){ keyboard.set(true); } public void disconnect(){} public void reconnect(BeamApi.Screen screen){}
                    public void sound(boolean on){ sound.set(on); } public boolean soundOn(){ return sound.get(); }
                    public String caption(){ return "1920 \u00d7 1080 \u00b7 60 FPS"; }
                })); overlay.get().connected(true);
            });
            waitOverlayLayout(layer.get());
            onUi(() -> {
                View button=layer.get().getChildAt(0); button.clearFocus();
                check(button.getWidth()==button.getHeight(),"Overlay must be square");
                check(button.getWidth()==BeamUi.dp(activity,64),"Overlay size setting");
                check(Math.abs(button.getAlpha()-.7f)<.001f,"Overlay opacity setting");
                check(button.getX()>=0 && button.getY()>=0 && button.getX()+button.getWidth()<=layer.get().getWidth(),"Overlay position");
                overlay.get().show(); check(overlay.get().blocked(),"Menu must block input");
                check(inputGate.get() && gamepadGate.get(),"Open menu must gate keyboard/mouse and gamepad independently");
                check(!overlay.get().viewOnly(),"Opening a menu must not change the next session to view-only");
            });
            settle(); waitMenu(overlay.get()); screenshot("session-menu");
            // ScrollView can consume a press to reveal an offscreen row before moving focus.
            // Check reachability, rather than assuming one key press for each item.
            moveFocus(overlay.get(), KeyEvent.KEYCODE_DPAD_DOWN, R.string.beam_disconnect);
            onUi(() -> check(activity.getString(R.string.beam_disconnect).equals(focused(overlay.get())), "D-pad must reach the final menu action through scrolling"));
            // A toggle keeps the menu open and shows its new state.
            moveFocus(overlay.get(), KeyEvent.KEYCODE_DPAD_UP, R.string.beam_sound);
            sendKeyDownUpSync(KeyEvent.KEYCODE_DPAD_CENTER); settle();
            onUi(() -> {
                check(!sound.get() && overlay.get().isMenuOpen() && overlay.get().blocked(), "Sound toggle keeps the menu open and input isolated");
                check(activity.getString(R.string.beam_sound).equals(focused(overlay.get())), "Focus stays on the toggled row");
            });
            screenshot("session-menu-sound-off");
            moveFocus(overlay.get(), KeyEvent.KEYCODE_DPAD_DOWN, R.string.beam_keyboard);
            sendKeyDownUpSync(KeyEvent.KEYCODE_DPAD_CENTER); settle();
            onUi(() -> { check(!overlay.get().isMenuOpen() && !overlay.get().blocked() && keyboard.get(), "Remote OK on an action must close menu and restore input");
                check(!inputGate.get() && !gamepadGate.get(),"Closing an action must restore both granted input paths"); overlay.get().show(); });
            settle(); waitMenu(overlay.get());
            sendKeyDownUpSync(KeyEvent.KEYCODE_BACK); settle();
            onUi(() -> {
                check(!overlay.get().isMenuOpen(),"Back must close menu"); check(!overlay.get().blocked(),"Closing menu restores controller input");
                overlay.get().close(); overlay.get().connected(true); overlay.get().show();
                check(layer.get().getChildAt(0).getVisibility()==View.GONE && !overlay.get().isMenuOpen(), "Late connection callback cannot revive a closed overlay");
            });
            protocol();
            onUi(() -> activity.finish());
            result.putString("stream","PASS: profiles, native TLS login, OpenSSL repeated connections and pinning, per-PC migration and settings activity, wrong password, certificate validation, cancellation, safe error status, clipboard, cards, phone/landscape bounds, D-pad focus, configurable square overlay, side menu toggles, next-session rights, menu input isolation");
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
    private void settle() { SystemClock.sleep(100); runOnMainSync(() -> {}); }
    /** Label of the focused menu row (rows carry it as their content description). */
    private String focused(BeamOverlay overlay) {
        try {
            java.lang.reflect.Field field = BeamOverlay.class.getDeclaredField("dialog"); field.setAccessible(true);
            android.app.Dialog menu = (android.app.Dialog) field.get(overlay);
            View focus = menu == null ? null : menu.getCurrentFocus();
            return focus == null || focus.getContentDescription() == null ? null : focus.getContentDescription().toString();
        } catch (Exception error) { throw new AssertionError(error); }
    }
    private void moveFocus(BeamOverlay overlay, int key, int label) {
        for (int i = 0; i < 20; i++) {
            AtomicReference<Boolean> reached = new AtomicReference<>(false);
            onUi(() -> reached.set(activity.getString(label).equals(focused(overlay))));
            if (reached.get()) return;
            sendKeyDownUpSync(key); settle();
        }
    }
    private Activity launch(Class<? extends Activity> type, Intent intent) {
        // Android 5's startActivitySync()/waitForIdleSync() may wait forever on animated views.
        // Wait for the actual window/layout instead, with a deadline.
        ActivityMonitor monitor = addMonitor(type.getName(), null, false);
        getTargetContext().startActivity(intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
        for (int attempt = 0; attempt < 150; attempt++) {
            Activity created = monitor.getLastActivity();
            if (created != null) { removeMonitor(monitor); settle(); return created; }
            SystemClock.sleep(100);
        }
        removeMonitor(monitor); throw new AssertionError("Activity did not launch: " + type.getSimpleName());
    }
    private void waitLayout(boolean landscape) {
        for(int attempt=0;attempt<200;attempt++) {
            AtomicReference<Boolean> ready=new AtomicReference<>(false);
            onUi(() -> {
                View view=activity.findViewById(R.id.beamControls);
                View decor=activity.getWindow().getDecorView();
                ready.set(view!=null && view.isShown() && view.getWidth()>0 && view.getHeight()>0 &&
                        decor.hasWindowFocus() &&
                        activity.getResources().getConfiguration().orientation == (landscape ? android.content.res.Configuration.ORIENTATION_LANDSCAPE : android.content.res.Configuration.ORIENTATION_PORTRAIT) &&
                        (landscape ? decor.getWidth()>decor.getHeight() : decor.getHeight()>decor.getWidth()));
            });
            if(ready.get()) return;
            SystemClock.sleep(100); settle();
        }
        throw new AssertionError("Home layout did not become visible");
    }
    private void waitOverlayLayout(FrameLayout parent) {
        for (int attempt=0; attempt<100; attempt++) {
            AtomicReference<Boolean> ready=new AtomicReference<>(false);
            onUi(() -> {
                View button=parent.getChildAt(0);
                ready.set(parent.isShown() && parent.getWidth()>0 && parent.getHeight()>0 &&
                        button.getWidth()>0 && button.getHeight()>0 && activity.getWindow().getDecorView().hasWindowFocus());
            });
            if (ready.get()) return;
            settle();
        }
        throw new AssertionError("Overlay test layer did not become visible");
    }
    private void waitMenu(BeamOverlay overlay) {
        for(int attempt=0;attempt<100;attempt++) {
            AtomicReference<Boolean> ready=new AtomicReference<>(false);
            onUi(() -> {
                try {
                    java.lang.reflect.Field field=BeamOverlay.class.getDeclaredField("dialog"); field.setAccessible(true);
                    android.app.Dialog dialog=(android.app.Dialog)field.get(overlay);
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
        for(int scenario=0;scenario<6;scenario++) {
            BeamApiTest test=new BeamApiTest();
            try {
                System.out.println("Beam UI: native TLS scenario " + scenario); test.setup();
                switch(scenario) {
                    case 0: test.unicodeLoginScreensModeAndClipboard(); break;
                    case 1: test.wrongPasswordCannotCompletePairing(); break;
                    case 2: test.tlsCertificateMustMatchReportedCertificate(); break;
                    case 3: test.rejectOversizedPreviewsAndXmlEntities(); break;
                    case 4: test.statusErrorsAreTypedWithoutServerPayload(); break;
                    case 5: test.closingApiCancelsInflightAndFutureRequests(); break;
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
        SharedPreferences a = BeamProfiles.preferences(getTargetContext(), "test-pc-a");
        a.edit().putString("list_fps", "144").commit();
        SharedPreferences b = BeamProfiles.preferences(getTargetContext(), "test-pc-b");
        check(b.getString("list_fps", "").equals("120"), "PC profile inherits existing settings");
        original.edit().putString("list_fps", "240").commit();
        check(a.getString("list_fps", "").equals("144") && b.getString("list_fps", "").equals("120"), "PC profiles must stay independent of global changes");
        BeamProfiles.options(getTargetContext(), "test-pc-a").edit().putBoolean("work", true).putBoolean("viewOnly", true).commit();
        SharedPreferences aWork = BeamProfiles.preferences(getTargetContext(), "test-pc-a");
        check(aWork.getString("list_fps", "").equals("30"), "Existing Work profile migration");
        aWork.edit().putString("list_fps", "90").commit();
        check(!BeamProfiles.work(getTargetContext(), "test-pc-b") && !BeamProfiles.viewOnly(getTargetContext(), "test-pc-b"), "Modes must not leak across PCs");
        BeamProfiles.options(getTargetContext(), "test-pc-a").edit().putBoolean("work", false).commit();
        check(PreferenceConfiguration.readPreferences(BeamProfiles.context(getTargetContext(), "test-pc-a")).fps == 144, "Full profile survived Work edits");
        original.edit().putString("list_fps", "120").putString("beam_overlay_size", "64").putString("beam_overlay_opacity", "70").commit();
    }
    private static android.widget.Button beamAction(View root, String text) {
        if (root instanceof android.widget.Button && ((android.widget.Button)root).getText().toString().equals(text)) return (android.widget.Button)root;
        if (root instanceof ViewGroup) for (int i=0; i<((ViewGroup)root).getChildCount(); i++) {
            android.widget.Button found = beamAction(((ViewGroup)root).getChildAt(i), text);
            if (found != null) return found;
        }
        return null;
    }
    private void internetSettings() throws Exception {
        ActivityMonitor internetMonitor = addMonitor(BeamEasyTierActivity.class.getName(), null, false);
        AtomicReference<Activity> current = new AtomicReference<>(launch(BeamEasyTierActivity.class,
                new Intent(getTargetContext(), BeamEasyTierActivity.class)));
        String invite = BeamEasyTierChecks.fixtureInvitation();
        // The ActivityMonitor observes creation before the window is focused.
        // On a phone's orientation transition, injecting D-pad keys earlier
        // sends them to the previous window rather than this settings page.
        boolean windowReady = false;
        try {
            for (int attempt=0; attempt<150; attempt++) {
                // Rotation can recreate this activity after launch() observes onCreate.
                // Keep checking the current instance instead of a destroyed decor view.
                Activity observed = internetMonitor.getLastActivity();
                if (observed != null) current.set(observed);
                AtomicReference<Boolean> ready = new AtomicReference<>(false);
                onUi(() -> {
                    Activity candidate = current.get();
                    View decor = candidate.getWindow().getDecorView();
                    ready.set(!candidate.isFinishing() && !candidate.isDestroyed() &&
                            decor.hasWindowFocus() && decor.getWidth()>0 && decor.getHeight()>0);
                });
                if (ready.get()) { windowReady = true; break; }
                settle();
            }
        } finally {
            removeMonitor(internetMonitor);
        }
        check(windowReady, "Internet settings window did not gain focus");
        final Activity internet = current.get();
        onUi(() -> {
            ViewGroup content = internet.findViewById(android.R.id.content);
            android.widget.ScrollView scroll = (android.widget.ScrollView)content.getChildAt(0);
            ViewGroup form = (ViewGroup)scroll.getChildAt(0);
            bounds(form);
            android.widget.EditText entry = null;
            for (int i=0; i<form.getChildCount(); i++) if (form.getChildAt(i) instanceof android.widget.EditText) entry = (android.widget.EditText)form.getChildAt(i);
            check(entry != null, "Internet invitation field");
            entry.setText(invite);
            check(beamAction(form, "Импортировать приглашение").performClick(), "Invitation import action");
            check(entry.getText().length()==0, "Imported key must leave the visible field");
        });
        settle();
        AtomicReference<android.widget.Button> connect = new AtomicReference<>();
        onUi(() -> {
            connect.set(beamAction(internet.findViewById(android.R.id.content), "Подключить сеть"));
            check(connect.get()!=null && connect.get().isEnabled()==(android.os.Build.VERSION.SDK_INT>=24), "EasyTier availability respects API floor");
            if (connect.get().isEnabled()) check(connect.get().requestFocus(), "Internet connect action accepts focus");
        });
        if (android.os.Build.VERSION.SDK_INT>=24) {
            // ScrollView may consume a key to reveal the preceding action.
            // Check bounded reachability as in the session menu test.
            for (int attempt=0; attempt<8; attempt++) {
                AtomicReference<Boolean> reached = new AtomicReference<>(false);
                onUi(() -> reached.set(beamAction(internet.findViewById(android.R.id.content), "Импортировать приглашение").hasFocus()));
                if (reached.get()) break;
                sendKeyDownUpSync(KeyEvent.KEYCODE_DPAD_UP); settle();
            }
            onUi(() -> check(beamAction(internet.findViewById(android.R.id.content), "Импортировать приглашение").hasFocus(), "TV remote reaches Internet actions; focus=" + (internet.getCurrentFocus()==null ? "none" : internet.getCurrentFocus().getClass().getSimpleName())));
        }
        onUi(internet::finish); settle();
        getTargetContext().getSharedPreferences(BeamEasyTierProfile.PREFERENCES, 0).edit().clear().commit();
        System.out.println("PASS: Internet settings bounds, invitation import, API floor and D-pad actions");
    }
    private void pcSettings() {
        com.limelight.preferences.StreamSettings settings = (com.limelight.preferences.StreamSettings) launch(com.limelight.preferences.StreamSettings.class,
                new Intent(getTargetContext(), com.limelight.preferences.StreamSettings.class)
                        .putExtra(BeamProfiles.UUID_EXTRA, "test-pc-a").putExtra(BeamProfiles.NAME_EXTRA, "Настройки ПК"));
        settle();
        runOnMainSync(() -> {
            SharedPreferences mapped = PreferenceManager.getDefaultSharedPreferences(settings);
            check(mapped.getString("list_fps", "").equals("144"), "Settings activity mapped to PC");
            mapped.edit().putString("list_fps", "90").commit();
            check(BeamProfiles.preferences(getTargetContext(), "test-pc-b").getString("list_fps", "").equals("120"), "Settings must leave other PC untouched");
            check(settings.getTitle().toString().contains("Настройки ПК"), "Settings title identifies the PC");
            check(((android.widget.TextView)settings.findViewById(R.id.beam_settings_title)).getText().toString().contains("Настройки ПК"), "Profile title visible inside settings");
            String report = BeamDiagnostics.report(settings, "test-pc-a", null, "SSLHandshakeException");
            check(report.contains("90 FPS") && !report.contains("test-pc-a") && !report.contains("Настройки ПК"), "Diagnostic report avoids pairing identity");
            settings.finish();
        }); settle();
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
