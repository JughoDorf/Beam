package com.limelight.beam;

import android.app.Activity;
import android.app.AlertDialog;
import android.app.Dialog;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.content.res.ColorStateList;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.ColorDrawable;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.InsetDrawable;
import android.graphics.drawable.StateListDrawable;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewConfiguration;
import android.view.Window;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.widget.ImageButton;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;
import com.limelight.R;
import java.util.List;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * Session button and menu in the style of the Windows client: a white Beam tile and a dark
 * panel beside it with icons, states and a side panel for screens and the clipboard.
 * In-activity only: no system overlay permission or background window is needed.
 */
public final class BeamOverlay {
    public interface Actions {
        void inputBlocked(boolean blocked, boolean gamepadBlocked);
        void menuCapture(boolean open);
        void statistics();
        void stretch();
        void keyboard();
        void disconnect();
        void reconnect(BeamApi.Screen screen);
        default void diagnostics() {}
        /** Sound of this session; the stream itself is unchanged. */
        default void sound(boolean on) {}
        default boolean soundOn() { return true; }
        default boolean statisticsShown() { return false; }
        default boolean stretched() { return false; }
        /** Stream size and frame rate for the menu header, e.g. "1920 × 1080 · 60 FPS". */
        default String caption() { return ""; }
    }
    // Colors of the Windows menu (client/app/streaming/beambar.cpp).
    private static final int PANEL = Color.argb(247, 22, 24, 30), BORDER = Color.argb(22, 255, 255, 255),
            FOCUS = Color.argb(44, 255, 255, 255), OPEN = Color.argb(30, 255, 255, 255), TEXT = Color.rgb(242, 244, 248),
            MUTED = Color.rgb(139, 147, 161), DISABLED = Color.rgb(104, 110, 122), DANGER = Color.rgb(255, 107, 107),
            ACCENT = Color.rgb(96, 160, 255), SEPARATOR = Color.argb(24, 255, 255, 255);
    private enum Sub { NONE, SCREENS, CLIPBOARD }
    private final Activity activity;
    private final BeamApi api;
    private final Actions actions;
    private final BeamSessionPolicy policy;
    private final ExecutorService worker = Executors.newSingleThreadExecutor();
    private final FrameLayout parent;
    private final ImageButton button;
    private Dialog dialog;
    private final java.util.List<AlertDialog> children = new java.util.ArrayList<>();
    private final String profileUuid;
    private final float opacity;
    private final View.OnLayoutChangeListener layoutListener;
    private boolean active, closed, busy;
    private float downX, downY, startX, startY;
    private boolean dragged;
    // Open menu: the main panel, the side panel and where the side panel opens.
    private LinearLayout rows, sideRows;
    private View sidePanel, openRow;
    private Sub open = Sub.NONE;
    private boolean drill, toRight = true;
    private List<BeamApi.Screen> screens;

    public BeamOverlay(Activity activity, FrameLayout parent, BeamApi api, boolean canControl, boolean viewOnly, Actions actions) {
        this.activity = activity; this.parent = parent; this.api = api; this.actions = actions;
        profileUuid = activity.getIntent().getBooleanExtra("BeamSession", false) ? activity.getIntent().getStringExtra(com.limelight.Game.EXTRA_PC_UUID) : null;
        android.content.SharedPreferences prefs = BeamProfiles.preferences(activity, profileUuid);
        int size = option(prefs.getString("beam_overlay_size", "48"), 48, 40, 80);
        opacity = option(prefs.getString("beam_overlay_opacity", "55"), 55, 35, 90) / 100f;
        policy = new BeamSessionPolicy(canControl, viewOnly, activity.getIntent().getBooleanExtra("BeamCanGamepad", canControl));
        button = new ImageButton(activity);
        button.setImageDrawable(logo()); button.setScaleType(ImageView.ScaleType.FIT_CENTER);
        button.setContentDescription(activity.getString(R.string.beam_overlay));
        int inset = Math.round(dp(size) * .14f); button.setPadding(inset, inset, inset, inset);
        // A white rounded tile with the Beam logo, as on Windows; the blue ring shows D-pad focus.
        button.setBackground(tile(dp(size)));
        button.setAlpha(opacity);
        button.setOnFocusChangeListener((v, focused) -> button.setAlpha(focused ? 1f : opacity));
        FrameLayout.LayoutParams layout = new FrameLayout.LayoutParams(dp(size), dp(size), Gravity.TOP | Gravity.LEFT);
        parent.addView(button, layout); button.setVisibility(View.GONE);
        button.setOnClickListener(view -> show());
        button.setOnTouchListener((view, event) -> {
            switch (event.getActionMasked()) {
                case MotionEvent.ACTION_DOWN:
                    downX = event.getRawX(); downY = event.getRawY(); startX = button.getX(); startY = button.getY(); dragged = false; button.setAlpha(.85f); return true;
                case MotionEvent.ACTION_MOVE:
                    float dx = event.getRawX() - downX, dy = event.getRawY() - downY;
                    if (Math.hypot(dx, dy) > ViewConfiguration.get(activity).getScaledTouchSlop()) dragged = true;
                    if (dragged) position(startX + dx, startY + dy); return true;
                case MotionEvent.ACTION_UP:
                    button.setAlpha(opacity);
                    if (dragged) savePosition(); else button.performClick(); return true;
                case MotionEvent.ACTION_CANCEL: button.setAlpha(opacity); return true;
            }
            return true;
        });
        layoutListener = (v, l, t, r, b, ol, ot, or, ob) -> restorePosition(); parent.addOnLayoutChangeListener(layoutListener);
        button.setOnHoverListener((v, e) -> { button.setAlpha(e.getAction() == MotionEvent.ACTION_HOVER_EXIT ? opacity : 1f); return false; });
    }
    private Drawable logo() {
        // The launcher foreground keeps the adaptive-icon safe zone around the hexagon.
        Drawable foreground = activity.getResources().getDrawable(R.mipmap.ic_launcher_foreground, activity.getTheme());
        int crop = -Math.round(foreground.getIntrinsicWidth() * .2f);
        return new InsetDrawable(foreground, crop, crop, crop, crop);
    }
    private Drawable tile(int size) {
        GradientDrawable white = new GradientDrawable(); white.setColor(Color.WHITE); white.setCornerRadius(size * .22f);
        white.setStroke(Math.max(1, dp(1) / 2), Color.argb(40, 0, 0, 0));
        GradientDrawable focused = new GradientDrawable(); focused.setColor(Color.WHITE); focused.setCornerRadius(size * .22f);
        focused.setStroke(dp(3), ACCENT);
        StateListDrawable states = new StateListDrawable();
        states.addState(new int[]{android.R.attr.state_focused}, focused);
        states.addState(new int[]{}, white);
        return states;
    }
    private static int option(String value, int fallback, int min, int max) {
        try { return Math.max(min, Math.min(Integer.parseInt(value), max)); } catch (NumberFormatException error) { return fallback; }
    }
    private int dp(int value) { return Math.round(value * activity.getResources().getDisplayMetrics().density); }
    private void position(float x, float y) {
        int left = dp(24), top = dp(24), right = dp(24), bottom = dp(24);
        if (android.os.Build.VERSION.SDK_INT >= 28 && parent.getRootWindowInsets() != null && parent.getRootWindowInsets().getDisplayCutout() != null) {
            android.view.DisplayCutout cutout = parent.getRootWindowInsets().getDisplayCutout();
            left = Math.max(left, cutout.getSafeInsetLeft()); top = Math.max(top, cutout.getSafeInsetTop());
            right = Math.max(right, cutout.getSafeInsetRight()); bottom = Math.max(bottom, cutout.getSafeInsetBottom());
        }
        button.setX(BeamOverlayGeometry.clamp(x, parent.getWidth(), button.getWidth(), left, right));
        button.setY(BeamOverlayGeometry.clamp(y, parent.getHeight(), button.getHeight(), top, bottom));
    }
    private String orientation() { return parent.getWidth() > parent.getHeight() ? "Landscape" : "Portrait"; }
    private void savePosition() {
        BeamProfiles.options(activity).edit().putFloat("overlayX" + orientation(), button.getX() / Math.max(1, parent.getWidth() - button.getWidth()))
                .putFloat("overlayY" + orientation(), button.getY() / Math.max(1, parent.getHeight() - button.getHeight())).apply();
    }
    private void restorePosition() {
        if (closed) return;
        android.content.SharedPreferences prefs = BeamProfiles.options(activity);
        position(prefs.getFloat("overlayX" + orientation(), prefs.getFloat("overlayX", .02f)) * (parent.getWidth() - button.getWidth()),
                prefs.getFloat("overlayY" + orientation(), prefs.getFloat("overlayY", .06f)) * (parent.getHeight() - button.getHeight()));
    }
    public void connected(boolean enabled) { if (closed) return; active = true; if (enabled) button.setVisibility(View.VISIBLE); restorePosition(); updateGate(); }
    private void updateGate() { actions.inputBlocked(policy.blocked(), policy.gamepadBlocked()); }
    public boolean blocked() { return policy.blocked(); }
    public boolean gamepadBlocked() { return policy.gamepadBlocked(); }
    public boolean viewOnly() { return policy.viewOnly(); }
    public boolean isMenuOpen() { return dialog != null; }

    public void show() {
        if (!active || closed || dialog != null || activity.isFinishing() || activity.isDestroyed()) return;
        policy.menu(true); updateGate(); actions.menuCapture(true);
        int width = parent.getWidth() > 0 ? parent.getWidth() : activity.getResources().getDisplayMetrics().widthPixels;
        int height = parent.getHeight() > 0 ? parent.getHeight() : activity.getResources().getDisplayMetrics().heightPixels;
        int[] tile = new int[2]; button.getLocationOnScreen(tile);
        boolean tileShown = button.getVisibility() == View.VISIBLE && button.getWidth() > 0;
        // Toward the wider half next to the tile, like the Windows menu.
        toRight = !tileShown || tile[0] + button.getWidth() / 2 < width / 2;
        int menuWidth = Math.min(dp(300), width - dp(32));
        drill = menuWidth + dp(8) + dp(280) + (tileShown ? button.getWidth() + dp(8) : 0) + dp(32) > width;

        dialog = new Dialog(activity);
        dialog.requestWindowFeature(Window.FEATURE_NO_TITLE);
        LinearLayout root = new LinearLayout(activity); root.setOrientation(LinearLayout.HORIZONTAL);
        root.setPadding(dp(12), dp(12), dp(12), dp(12)); root.setClipToPadding(false);
        LinearLayout main = panel();
        main.addView(header(), new LinearLayout.LayoutParams(-1, -2));
        rows = new LinearLayout(activity); rows.setOrientation(LinearLayout.VERTICAL);
        ScrollView scroll = new BoundedScroll(activity, height - dp(80)); scroll.addView(rows); scroll.setVerticalScrollBarEnabled(false);
        main.addView(scroll, new LinearLayout.LayoutParams(-1, -2));
        LinearLayout side = panel(); sidePanel = side;
        sideRows = new LinearLayout(activity); sideRows.setOrientation(LinearLayout.VERTICAL);
        ScrollView sideScroll = new BoundedScroll(activity, height - dp(80)); sideScroll.addView(sideRows); sideScroll.setVerticalScrollBarEnabled(false);
        side.addView(sideScroll, new LinearLayout.LayoutParams(-1, -2)); side.setVisibility(View.GONE);
        LinearLayout.LayoutParams mainLayout = new LinearLayout.LayoutParams(menuWidth, -2), sideLayout = new LinearLayout.LayoutParams(dp(280), -2);
        if (toRight) { sideLayout.leftMargin = dp(8); root.addView(main, mainLayout); root.addView(side, sideLayout); }
        else { sideLayout.rightMargin = dp(8); root.addView(side, sideLayout); root.addView(main, mainLayout); }
        open = Sub.NONE; openRow = null;
        fillMain(-1);
        dialog.setContentView(root);
        dialog.setCanceledOnTouchOutside(true);
        dialog.setOnKeyListener((d, key, event) -> keyPressed(key, event));
        dialog.setOnDismissListener(d -> { closeChildren(); dialog = null; rows = sideRows = null; sidePanel = openRow = null; policy.menu(false); updateGate(); actions.menuCapture(false); });
        Window window = dialog.getWindow();
        window.setBackgroundDrawable(new ColorDrawable(Color.TRANSPARENT));
        window.setDimAmount(.25f);
        WindowManager.LayoutParams attributes = window.getAttributes();
        attributes.width = WindowManager.LayoutParams.WRAP_CONTENT; attributes.height = WindowManager.LayoutParams.WRAP_CONTENT;
        attributes.gravity = Gravity.TOP | (toRight ? Gravity.LEFT : Gravity.RIGHT);
        // Beside the tile; the root padding leaves room for the panel shadow.
        attributes.x = !tileShown ? (width - menuWidth) / 2 - dp(12) : toRight ? tile[0] + button.getWidth() + dp(8) - dp(12) : width - tile[0] + dp(8) - dp(12);
        attributes.y = tileShown ? Math.max(0, tile[1] - dp(12)) : dp(24);
        window.setAttributes(attributes);
        dialog.show();
        focusFirst(rows);
    }

    private LinearLayout panel() {
        LinearLayout panel = new LinearLayout(activity); panel.setOrientation(LinearLayout.VERTICAL);
        GradientDrawable background = new GradientDrawable(); background.setColor(PANEL); background.setCornerRadius(dp(11));
        background.setStroke(Math.max(1, dp(1) / 2), BORDER);
        panel.setBackground(background); panel.setPadding(dp(6), dp(6), dp(6), dp(6)); panel.setElevation(dp(10));
        return panel;
    }
    private View header() {
        LinearLayout header = new LinearLayout(activity); header.setOrientation(LinearLayout.HORIZONTAL);
        header.setPadding(dp(10), dp(6), dp(10), dp(8)); header.setGravity(Gravity.CENTER_VERTICAL);
        String name = activity.getIntent().getStringExtra(com.limelight.Game.EXTRA_PC_NAME);
        String caption = actions.caption();
        TextView title = label(caption.isEmpty() ? (name == null ? "Beam" : name) : caption, MUTED, 12);
        header.addView(title, new LinearLayout.LayoutParams(0, -2, 1));
        header.addView(label(activity.getString(R.string.beam_menu_hint), MUTED, 12));
        return header;
    }
    private TextView label(String text, int color, int size) {
        TextView label = new TextView(activity); label.setText(text); label.setTextColor(color); label.setTextSize(size);
        label.setSingleLine(true); label.setEllipsize(android.text.TextUtils.TruncateAt.END);
        return label;
    }

    /** One menu row: icon, label, then a state, a check mark or the arrow of a side panel. */
    private interface RowAction { void run(View row); }
    private View row(LinearLayout list, int icon, String text, String state, Boolean checked, boolean submenu, boolean enabled, boolean danger, Runnable action) {
        return row(list, icon, text, state, checked, submenu ? Sub.NONE : null, enabled, danger, row -> action.run());
    }
    /** `side` is non-null for a row that opens a side panel (Sub.NONE: none to open yet). */
    private View row(LinearLayout list, int icon, String text, String state, Boolean checked, Sub side, boolean enabled, boolean danger, RowAction action) {
        boolean submenu = side != null;
        LinearLayout row = new LinearLayout(activity); row.setOrientation(LinearLayout.HORIZONTAL); row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(dp(10), 0, dp(8), 0); row.setMinimumHeight(dp(42));
        row.setFocusable(true); row.setClickable(true); row.setContentDescription(text);
        StateListDrawable background = new StateListDrawable();
        background.addState(new int[]{android.R.attr.state_focused}, rounded(FOCUS));
        background.addState(new int[]{android.R.attr.state_pressed}, rounded(FOCUS));
        background.addState(new int[]{android.R.attr.state_hovered}, rounded(FOCUS));
        background.addState(new int[]{android.R.attr.state_activated}, rounded(OPEN));
        row.setBackground(background);
        int color = !enabled ? DISABLED : danger ? DANGER : TEXT;
        ImageView image = new ImageView(activity); image.setImageResource(icon); image.setImageTintList(ColorStateList.valueOf(color));
        LinearLayout.LayoutParams imageLayout = new LinearLayout.LayoutParams(dp(20), dp(20)); imageLayout.rightMargin = dp(14);
        row.addView(image, imageLayout);
        row.addView(label(text, color, 15), new LinearLayout.LayoutParams(0, -2, 1));
        if (state != null) row.addView(label(state, MUTED, 13));
        if (checked != null && checked || submenu) {
            ImageView mark = new ImageView(activity);
            mark.setImageResource(submenu ? (toRight || drill ? R.drawable.ic_beam_menu_chevron : R.drawable.ic_beam_menu_back) : R.drawable.ic_beam_menu_check);
            mark.setImageTintList(ColorStateList.valueOf(submenu ? (enabled ? MUTED : DISABLED) : ACCENT));
            LinearLayout.LayoutParams markLayout = new LinearLayout.LayoutParams(dp(16), dp(16)); markLayout.leftMargin = dp(8);
            row.addView(mark, markLayout);
        }
        // Disabled rows stay reachable with the D-pad and say why they do nothing.
        row.setOnClickListener(v -> { if (busy) return; if (enabled) action.run(v); else toast(activity.getString(R.string.beam_no_control)); });
        if (submenu && enabled && side != Sub.NONE) {
            row.setTag(side);
            // A mouse over a submenu row opens its panel, as on Windows.
            row.setOnHoverListener((v, e) -> { if (e.getAction() == MotionEvent.ACTION_HOVER_ENTER && !drill && open != side) action.run(v); return false; });
        }
        list.addView(row, new LinearLayout.LayoutParams(-1, -2));
        return row;
    }
    private Drawable rounded(int color) {
        GradientDrawable shape = new GradientDrawable(); shape.setColor(color); shape.setCornerRadius(dp(7)); return shape;
    }
    private void separator(LinearLayout list) {
        View line = new View(activity); line.setBackgroundColor(SEPARATOR);
        LinearLayout.LayoutParams layout = new LinearLayout.LayoutParams(-1, Math.max(1, dp(1) / 2));
        layout.topMargin = dp(4); layout.bottomMargin = dp(4); layout.leftMargin = dp(6); layout.rightMargin = dp(6);
        list.addView(line, layout);
    }

    /** The main panel; `focus` keeps the focused row after a state change. */
    private void fillMain(int focus) {
        rows.removeAllViews();
        if (api != null) {
            boolean viewOnly = policy.viewOnly();
            row(rows, R.drawable.ic_beam_menu_view, activity.getString(policy.canControl() ? R.string.beam_view_only : R.string.beam_menu_view_only_user),
                    null, viewOnly, false, policy.canControl(), false, () -> {
                        boolean target = !policy.viewOnly(); policy.changing(); updateGate();
                        request(() -> api.viewOnly(target), () -> { policy.acknowledged(target); BeamProfiles.options(activity, profileUuid).edit().putBoolean("viewOnly", target).apply(); updateGate(); dismiss(); });
                    });
        }
        boolean sound = actions.soundOn();
        row(rows, sound ? R.drawable.ic_beam_menu_sound : R.drawable.ic_beam_menu_sound_off, activity.getString(R.string.beam_sound),
                activity.getString(sound ? R.string.beam_on : R.string.beam_off), null, false, true, false, () -> { actions.sound(!actions.soundOn()); refreshMain(); });
        if (api != null) {
            View screensRow = row(rows, R.drawable.ic_beam_menu_screens, activity.getString(R.string.beam_screens), null, null, Sub.SCREENS, true, false, v -> openSide(Sub.SCREENS, v));
            if (open == Sub.SCREENS) { openRow = screensRow; screensRow.setActivated(true); }
        }
        row(rows, R.drawable.ic_beam_menu_stretch, activity.getString(R.string.beam_stretch), null, actions.stretched(), false, true, false, () -> { actions.stretch(); refreshMain(); });
        row(rows, R.drawable.ic_beam_menu_stats, activity.getString(R.string.beam_menu_stats), null, actions.statisticsShown(), false, true, false, () -> { actions.statistics(); refreshMain(); });
        row(rows, R.drawable.ic_beam_menu_keyboard, activity.getString(R.string.beam_keyboard), null, null, false, !policy.viewOnly(), false, () -> { dismiss(); actions.keyboard(); });
        if (api != null) {
            boolean clipboard = policy.canControl() && !policy.viewOnly();
            View clipboardRow = row(rows, R.drawable.ic_beam_menu_clipboard, activity.getString(R.string.beam_menu_clipboard), null, null, Sub.CLIPBOARD, clipboard, false, v -> openSide(Sub.CLIPBOARD, v));
            if (open == Sub.CLIPBOARD) { openRow = clipboardRow; clipboardRow.setActivated(true); }
        }
        row(rows, R.drawable.ic_beam_menu_diagnostics, activity.getString(R.string.beam_menu_diagnostics), null, null, false, true, false, actions::diagnostics);
        row(rows, R.drawable.ic_beam_menu_hide, activity.getString(R.string.beam_menu_hide), null, null, false, true, false, () -> {
            button.setVisibility(View.GONE); dismiss(); toast(activity.getString(R.string.beam_overlay_restore));
        });
        separator(rows);
        row(rows, R.drawable.ic_beam_menu_disconnect, activity.getString(R.string.beam_disconnect), null, null, false, true, true, () -> { active = false; dismiss(); actions.disconnect(); });
        if (focus >= 0) focusRow(rows, focus);
    }
    private void refreshMain() {
        if (rows == null) return;
        fillMain(indexOf(rows, rows.findFocus()));
    }
    private static int indexOf(LinearLayout list, View focus) {
        while (focus != null && focus.getParent() != list) focus = focus.getParent() instanceof View ? (View) focus.getParent() : null;
        return focus == null ? -1 : list.indexOfChild(focus);
    }
    private static void focusRow(LinearLayout list, int index) {
        View row = list.getChildAt(Math.min(index, list.getChildCount() - 1));
        if (row != null && row.isFocusable()) row.requestFocus(); else focusFirst(list);
    }
    private static void focusFirst(LinearLayout list) {
        for (int i = 0; i < list.getChildCount(); i++) if (list.getChildAt(i).isFocusable()) { list.getChildAt(i).requestFocus(); return; }
    }

    /** A side panel beside the menu, or the menu's own panel with a back row on narrow screens. */
    private void openSide(Sub sub, View from) {
        if (dialog == null || busy) return;
        boolean focused = from.isFocused();
        if (open == sub && !drill && sidePanel.getVisibility() == View.VISIBLE) { if (focused) focusFirst(sideRows); return; }
        open = sub;
        LinearLayout target = drill ? rows : sideRows;
        target.removeAllViews();
        if (drill) row(target, R.drawable.ic_beam_menu_back, activity.getString(R.string.beam_back), null, null, false, true, false, this::closeSide);
        else {
            for (int i = 0; i < rows.getChildCount(); i++) rows.getChildAt(i).setActivated(false);
            openRow = from; openRow.setActivated(true);
            sidePanel.setVisibility(View.VISIBLE);
        }
        // Keyboard and remote move into the panel; a hovering mouse keeps the focus where it is.
        boolean move = drill || focused;
        if (sub == Sub.CLIPBOARD) {
            row(target, R.drawable.ic_beam_menu_send, activity.getString(R.string.beam_menu_send), null, null, false, true, false, this::sendClipboard);
            row(target, R.drawable.ic_beam_menu_receive, activity.getString(R.string.beam_menu_receive), null, null, false, true, false, this::receiveClipboard);
            if (move) focusFirst(target);
        } else {
            TextView loading = label(activity.getString(R.string.beam_loading), MUTED, 14); loading.setPadding(dp(10), dp(10), dp(10), dp(10));
            target.addView(loading);
            request(() -> {
                List<BeamApi.Screen> list = api.screens();
                activity.runOnUiThread(() -> { screens = list; if (open == Sub.SCREENS && dialog != null) fillScreens(target, move); });
            }, () -> {});
        }
    }
    private void fillScreens(LinearLayout target, boolean move) {
        target.removeView(target.getChildAt(target.getChildCount() - 1)); // "Загрузка…"
        if (screens.isEmpty()) { TextView none = label(activity.getString(R.string.beam_no_screens), MUTED, 14); none.setPadding(dp(10), dp(10), dp(10), dp(10)); target.addView(none); return; }
        int current = activity.getIntent().getIntExtra(com.limelight.Game.EXTRA_APP_ID, -1);
        for (BeamApi.Screen screen : screens) {
            row(target, screen.virtual ? R.drawable.ic_beam_menu_virtual : R.drawable.ic_beam_menu_screen, screen.title, null, screen.id == current,
                    false, true, false, () -> chooseScreen(screen));
        }
        if (move) focusFirst(target);
    }
    private void chooseScreen(BeamApi.Screen screen) {
        if (screen.virtual) {
            track(new AlertDialog.Builder(activity).setMessage(R.string.beam_reconnect_question).setNegativeButton(android.R.string.cancel, null)
                    .setPositiveButton(R.string.beam_connect, (d, w) -> { dismiss(); actions.reconnect(screen); }).create());
        } else request(() -> api.switchScreen(screen.id), this::dismiss);
    }
    private void closeSide() {
        if (open == Sub.NONE || dialog == null) return;
        open = Sub.NONE;
        if (drill) { fillMain(-1); focusFirst(rows); return; }
        sideRows.removeAllViews(); sidePanel.setVisibility(View.GONE);
        View parentRow = openRow; openRow = null;
        for (int i = 0; i < rows.getChildCount(); i++) rows.getChildAt(i).setActivated(false);
        if (parentRow != null) parentRow.requestFocus(); else focusFirst(rows);
    }
    private boolean keyPressed(int key, KeyEvent event) {
        boolean inSide = !drill && sideRows != null && sideRows.findFocus() != null;
        int toParent = toRight ? KeyEvent.KEYCODE_DPAD_LEFT : KeyEvent.KEYCODE_DPAD_RIGHT;
        int toSide = toRight ? KeyEvent.KEYCODE_DPAD_RIGHT : KeyEvent.KEYCODE_DPAD_LEFT;
        if (key == KeyEvent.KEYCODE_BACK || key == KeyEvent.KEYCODE_ESCAPE || (inSide && key == toParent)) {
            if (open == Sub.NONE) return false; // Back closes the menu.
            if (event.getAction() == KeyEvent.ACTION_UP) closeSide();
            return true;
        }
        if (key == KeyEvent.KEYCODE_MENU || key == KeyEvent.KEYCODE_F10) {
            if (event.getAction() == KeyEvent.ACTION_UP) dismiss();
            return true;
        }
        if (key == toSide && !inSide && !drill && rows != null && rows.findFocus() != null) {
            // → on «Экраны» or «Буфер обмена» opens the side panel and moves into it.
            View focused = rows.getChildAt(indexOf(rows, rows.findFocus()));
            if (focused != null && focused.getTag() instanceof Sub) {
                if (event.getAction() == KeyEvent.ACTION_UP) openSide((Sub) focused.getTag(), focused);
                return true;
            }
        }
        return false;
    }

    private void sendClipboard() {
        ClipboardManager clipboard = (ClipboardManager) activity.getSystemService(Context.CLIPBOARD_SERVICE);
        ClipData data = clipboard.getPrimaryClip();
        CharSequence text = data != null && data.getItemCount() > 0 ? data.getItemAt(0).getText() : null;
        if (text == null || text.toString().getBytes(java.nio.charset.StandardCharsets.UTF_8).length > 65536) { toast(activity.getString(R.string.beam_clipboard_empty)); return; }
        request(() -> api.clipboard(text.toString()), () -> toast(activity.getString(R.string.beam_clipboard_sent)));
    }
    private void receiveClipboard() {
        request(() -> {
            String text = api.clipboard();
            activity.runOnUiThread(() -> { if (!closed && active) {
                ((ClipboardManager) activity.getSystemService(Context.CLIPBOARD_SERVICE)).setPrimaryClip(ClipData.newPlainText("Beam", text));
                toast(activity.getString(R.string.beam_clipboard_copied));
            } });
        }, () -> {});
    }
    private interface RequestAction { void run() throws Exception; }
    private void request(RequestAction action, Runnable success) {
        if (busy || closed) return; busy = true;
        worker.execute(() -> {
            try { action.run(); activity.runOnUiThread(() -> { busy = false; if (!closed && active) success.run(); }); }
            catch (Exception error) { activity.runOnUiThread(() -> { busy = false; if (closed || !active) return; if (policy.changingMode()) { policy.failed(); updateGate(); } toast(activity.getString(BeamErrors.message(error))); }); }
        });
    }
    private void toast(String text) { Toast.makeText(activity, text, Toast.LENGTH_LONG).show(); }
    private void dismiss() { if (dialog != null) dialog.dismiss(); }
    private void track(AlertDialog child) { children.add(child); child.setOnDismissListener(d -> children.remove(child)); child.show(); }
    private void closeChildren() { for (AlertDialog child : new java.util.ArrayList<>(children)) child.dismiss(); children.clear(); }
    public void close() { closed = true; active = false; policy.changing(); updateGate(); closeChildren(); dismiss(); parent.removeOnLayoutChangeListener(layoutListener); button.setVisibility(View.GONE); worker.shutdownNow(); if (api != null) api.close(); }

    /** Scrolls only when the rows do not fit on screen. */
    private static final class BoundedScroll extends ScrollView {
        private final int max;
        BoundedScroll(Context context, int max) { super(context); this.max = Math.max(max, 1); }
        @Override protected void onMeasure(int width, int height) {
            int size = MeasureSpec.getSize(height), mode = MeasureSpec.getMode(height);
            super.onMeasure(width, MeasureSpec.makeMeasureSpec(mode == MeasureSpec.UNSPECIFIED ? max : Math.min(size, max), MeasureSpec.AT_MOST));
        }
    }
}
