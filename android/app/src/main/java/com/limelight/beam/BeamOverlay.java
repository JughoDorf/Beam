package com.limelight.beam;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.graphics.Color;
import android.graphics.drawable.GradientDrawable;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewConfiguration;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.ImageButton;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.Toast;
import com.limelight.R;
import java.util.List;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/** An in-activity overlay: no system overlay permission or background window is needed. */
public final class BeamOverlay {
    public interface Actions {
        void inputBlocked(boolean blocked);
        void menuCapture(boolean open);
        void statistics();
        void stretch();
        void keyboard();
        void disconnect();
        void reconnect(BeamApi.Screen screen);
        default void diagnostics() {}
    }
    private final Activity activity;
    private final BeamApi api;
    private final Actions actions;
    private final BeamSessionPolicy policy;
    private final ExecutorService worker = Executors.newSingleThreadExecutor();
    private final FrameLayout parent;
    private final ImageButton button;
    private AlertDialog dialog;
    private final java.util.List<AlertDialog> children = new java.util.ArrayList<>();
    private final String profileUuid;
    private final float opacity;
    private final View.OnLayoutChangeListener layoutListener;
    private boolean active, closed, busy;
    private float downX, downY, startX, startY;
    private boolean dragged;
    public BeamOverlay(Activity activity, FrameLayout parent, BeamApi api, boolean canControl, boolean viewOnly, Actions actions) {
        this.activity = activity; this.parent = parent; this.api = api; this.actions = actions;
        profileUuid = activity.getIntent().getBooleanExtra("BeamSession", false) ? activity.getIntent().getStringExtra(com.limelight.Game.EXTRA_PC_UUID) : null;
        android.content.SharedPreferences prefs = BeamProfiles.preferences(activity, profileUuid);
        int size = option(prefs.getString("beam_overlay_size", "48"), 48, 40, 80);
        opacity = option(prefs.getString("beam_overlay_opacity", "55"), 55, 35, 90) / 100f;
        policy = new BeamSessionPolicy(canControl, viewOnly);
        button = new ImageButton(activity); button.setImageResource(R.mipmap.ic_launcher);
        button.setContentDescription(activity.getString(R.string.beam_overlay)); button.setPadding(dp(7),dp(7),dp(7),dp(7));
        GradientDrawable background = new GradientDrawable(); background.setColor(Color.rgb(24,32,48)); background.setCornerRadius(dp(8));
        button.setBackground(background); button.setAlpha(opacity); button.setScaleType(android.widget.ImageView.ScaleType.FIT_CENTER);
        button.setOnFocusChangeListener((v, focused) -> button.setAlpha(focused ? 1f : opacity));
        FrameLayout.LayoutParams layout = new FrameLayout.LayoutParams(dp(size),dp(size), Gravity.TOP | Gravity.LEFT);
        parent.addView(button, layout); button.setVisibility(View.GONE);
        button.setOnClickListener(view -> show());
        button.setOnTouchListener((view,event) -> {
            switch (event.getActionMasked()) {
                case MotionEvent.ACTION_DOWN:
                    downX = event.getRawX(); downY = event.getRawY(); startX = button.getX(); startY = button.getY(); dragged = false; button.setAlpha(.85f); return true;
                case MotionEvent.ACTION_MOVE:
                    float dx = event.getRawX()-downX, dy = event.getRawY()-downY;
                    if (Math.hypot(dx,dy) > ViewConfiguration.get(activity).getScaledTouchSlop()) dragged = true;
                    if (dragged) position(startX+dx,startY+dy); return true;
                case MotionEvent.ACTION_UP:
                    button.setAlpha(opacity);
                    if (dragged) savePosition(); else button.performClick(); return true;
                case MotionEvent.ACTION_CANCEL: button.setAlpha(opacity); return true;
            }
            return true;
        });
        layoutListener = (v,l,t,r,b,ol,ot,or,ob) -> restorePosition(); parent.addOnLayoutChangeListener(layoutListener);
        button.setOnHoverListener((v,e) -> { button.setAlpha(e.getAction()==MotionEvent.ACTION_HOVER_EXIT ? opacity : 1f); return false; });
    }
    private static int option(String value, int fallback, int min, int max) {
        try { return Math.max(min, Math.min(Integer.parseInt(value), max)); } catch (NumberFormatException error) { return fallback; }
    }
    private int dp(int value) { return Math.round(value*activity.getResources().getDisplayMetrics().density); }
    private void position(float x,float y) {
        int left=dp(24), top=dp(24), right=dp(24), bottom=dp(24);
        if (android.os.Build.VERSION.SDK_INT >= 28 && parent.getRootWindowInsets()!=null && parent.getRootWindowInsets().getDisplayCutout()!=null) {
            android.view.DisplayCutout cutout=parent.getRootWindowInsets().getDisplayCutout();
            left=Math.max(left,cutout.getSafeInsetLeft()); top=Math.max(top,cutout.getSafeInsetTop());
            right=Math.max(right,cutout.getSafeInsetRight()); bottom=Math.max(bottom,cutout.getSafeInsetBottom());
        }
        button.setX(BeamOverlayGeometry.clamp(x, parent.getWidth(), button.getWidth(), left, right));
        button.setY(BeamOverlayGeometry.clamp(y, parent.getHeight(), button.getHeight(), top, bottom));
    }
    private String orientation() { return parent.getWidth() > parent.getHeight() ? "Landscape" : "Portrait"; }
    private void savePosition() {
        BeamProfiles.options(activity).edit().putFloat("overlayX" + orientation(),button.getX()/Math.max(1,parent.getWidth()-button.getWidth()))
                .putFloat("overlayY" + orientation(),button.getY()/Math.max(1,parent.getHeight()-button.getHeight())).apply();
    }
    private void restorePosition() {
        if (closed) return;
        android.content.SharedPreferences prefs = BeamProfiles.options(activity);
        position(prefs.getFloat("overlayX" + orientation(), prefs.getFloat("overlayX", .02f))*(parent.getWidth()-button.getWidth()),
                prefs.getFloat("overlayY" + orientation(), prefs.getFloat("overlayY", .06f))*(parent.getHeight()-button.getHeight()));
    }
    public void connected(boolean enabled) { if (closed) return; active = true; if (enabled) button.setVisibility(View.VISIBLE); restorePosition(); updateGate(); }
    private void updateGate() { actions.inputBlocked(policy.blocked()); }
    public boolean blocked() { return policy.blocked(); }
    public boolean viewOnly() { return policy.viewOnly(); }
    public boolean isMenuOpen() { return dialog != null; }
    public void show() {
        if (!active || closed || dialog != null || activity.isFinishing() || activity.isDestroyed()) return;
        policy.menu(true); updateGate(); actions.menuCapture(true);
        ScrollView scroll = new ScrollView(activity);
        LinearLayout items = new LinearLayout(activity); items.setOrientation(LinearLayout.VERTICAL); items.setPadding(dp(12),dp(8),dp(12),dp(8)); scroll.addView(items);
        if (api != null) {
            item(items, policy.viewOnly() ? R.string.beam_enable_control : R.string.beam_enable_view, () -> {
                if (!policy.canControl()) { toast(activity.getString(R.string.beam_no_control)); return; }
                boolean target = !policy.viewOnly(); policy.changing(); updateGate();
                request(() -> api.viewOnly(target), () -> { policy.acknowledged(target); BeamProfiles.options(activity, profileUuid).edit().putBoolean("viewOnly",target).apply(); updateGate(); dismiss(); });
            });
            item(items, R.string.beam_screens, this::screens);
            item(items, R.string.beam_clipboard_send, () -> {
                if (policy.viewOnly() || !policy.canControl()) { toast(activity.getString(R.string.beam_no_control)); return; }
                ClipboardManager clipboard = (ClipboardManager) activity.getSystemService(Context.CLIPBOARD_SERVICE);
                ClipData data = clipboard.getPrimaryClip();
                CharSequence text = data != null && data.getItemCount() > 0 ? data.getItemAt(0).getText() : null;
                if (text == null || text.toString().getBytes(java.nio.charset.StandardCharsets.UTF_8).length > 65536) { toast(activity.getString(R.string.beam_clipboard_empty)); return; }
                request(() -> api.clipboard(text.toString()), () -> toast(activity.getString(R.string.beam_clipboard_sent)));
            });
            item(items, R.string.beam_clipboard_get, () -> {
                if (policy.viewOnly() || !policy.canControl()) { toast(activity.getString(R.string.beam_no_control)); return; }
                request(() -> {
                    String text = api.clipboard();
                    activity.runOnUiThread(() -> { if (!closed && active) {
                        ((ClipboardManager)activity.getSystemService(Context.CLIPBOARD_SERVICE)).setPrimaryClip(ClipData.newPlainText("Beam",text));
                        toast(activity.getString(R.string.beam_clipboard_copied));
                    } });
                }, () -> {});
            });
        }
        item(items,R.string.beam_stats,actions::statistics);
        item(items,R.string.beam_diagnostics,actions::diagnostics);
        item(items,R.string.beam_stretch,actions::stretch);
        item(items,R.string.beam_keyboard,() -> { dismiss(); if (!policy.viewOnly()) actions.keyboard(); });
        item(items,R.string.beam_hide_overlay,() -> { button.setVisibility(View.GONE); dismiss(); toast(activity.getString(R.string.beam_overlay_restore)); });
        item(items,R.string.beam_disconnect,() -> { active = false; dismiss(); actions.disconnect(); });
        item(items,R.string.beam_continue,this::dismiss);
        dialog = new AlertDialog.Builder(activity).setTitle("Beam · " + activity.getIntent().getStringExtra(com.limelight.Game.EXTRA_PC_NAME)).setView(scroll).create();
        dialog.setOnDismissListener(d -> { closeChildren(); dialog = null; policy.menu(false); updateGate(); actions.menuCapture(false); });
        dialog.show();
        dialog.getWindow().setBackgroundDrawable(new android.graphics.drawable.ColorDrawable(Color.rgb(23,29,40)));
        items.getChildAt(0).requestFocus();
    }
    private void item(LinearLayout list,int label,Runnable action) {
        Button row = BeamUi.button(activity, activity.getString(label)); list.addView(row, BeamUi.row(activity));
        row.setOnClickListener(v -> { if (!busy) action.run(); });
    }
    private void screens() {
        request(() -> {
            List<BeamApi.Screen> screens = api.screens();
            activity.runOnUiThread(() -> {
                if (closed || !active || dialog == null) return;
                if (screens.isEmpty()) { toast(activity.getString(R.string.beam_no_screens)); return; }
                AlertDialog selection = new AlertDialog.Builder(activity).setTitle(R.string.beam_screens)
                        .setItems(screens.stream().map(s -> s.title).toArray(String[]::new), (d,index) -> {
                            BeamApi.Screen screen = screens.get(index);
                            if (screen.virtual) {
                                track(new AlertDialog.Builder(activity).setMessage(R.string.beam_reconnect_question).setNegativeButton(android.R.string.cancel,null)
                                        .setPositiveButton(R.string.beam_connect,(dd,w) -> { dismiss(); actions.reconnect(screen); }).create());
                            } else request(() -> api.switchScreen(screen.id), this::dismiss);
                        }).create();
                track(selection);
            });
        }, () -> {});
    }
    private interface RequestAction { void run() throws Exception; }
    private void request(RequestAction action,Runnable success) {
        if (busy || closed) return; busy = true;
        worker.execute(() -> {
            try { action.run(); activity.runOnUiThread(() -> { busy = false; if (!closed && active) success.run(); }); }
            catch (Exception error) { activity.runOnUiThread(() -> { busy = false; if (closed || !active) return; if (policy.changingMode()) { policy.failed(); updateGate(); } toast(activity.getString(BeamErrors.message(error))); }); }
        });
    }
    private void toast(String text) { Toast.makeText(activity,text,Toast.LENGTH_LONG).show(); }
    private void dismiss() { if (dialog != null) dialog.dismiss(); }
    private void track(AlertDialog child) { children.add(child); child.setOnDismissListener(d -> children.remove(child)); child.show(); }
    private void closeChildren() { for (AlertDialog child : new java.util.ArrayList<>(children)) child.dismiss(); children.clear(); }
    public void close() { closed = true; active = false; policy.changing(); updateGate(); closeChildren(); dismiss(); parent.removeOnLayoutChangeListener(layoutListener); button.setVisibility(View.GONE); worker.shutdownNow(); if (api != null) api.close(); }
}
