package com.limelight.beam;

import android.app.Activity;
import android.content.Context;
import android.content.ContextWrapper;
import android.content.SharedPreferences;
import android.preference.PreferenceManager;
import android.widget.LinearLayout;
import android.widget.RadioButton;
import android.widget.RadioGroup;
import android.widget.Switch;
import com.limelight.R;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.HashSet;
import java.util.Map;
import java.util.Set;

/** Global defaults seed independent Full/Work profiles for each computer once. */
public final class BeamProfiles {
    public static final String UUID_EXTRA = "BeamProfileUUID";
    public static final String NAME_EXTRA = "BeamProfileName";
    private BeamProfiles() {}
    private static Context storage(Context context) {
        Context app = context.getApplicationContext();
        return app == null ? context : app;
    }
    private static String suffix(String uuid) {
        if (uuid == null || uuid.isEmpty()) return "";
        try {
            byte[] digest = MessageDigest.getInstance("SHA-256").digest(uuid.getBytes(StandardCharsets.UTF_8));
            return "_" + BeamCrypto.hex(digest);
        } catch (java.security.NoSuchAlgorithmException impossible) { throw new AssertionError(impossible); }
    }
    public static SharedPreferences options(Context context) { return options(context, null); }
    public static SharedPreferences options(Context context, String uuid) {
        return storage(context).getSharedPreferences("BeamOptions" + suffix(uuid), Context.MODE_PRIVATE);
    }
    public static synchronized void migrateHost(Context context, String previous, String current) {
        Context raw = storage(context);
        // Only profile choices move. Server certificates and login state are never inherited.
        String[] names = {"BeamOptions", "BeamProfile"};
        for (String name : names) {
            String[] modes = name.equals("BeamOptions") ? new String[]{""} : new String[]{"_full", "_work"};
            for (String mode : modes) {
                SharedPreferences old = raw.getSharedPreferences(name + suffix(previous) + mode, Context.MODE_PRIVATE);
                SharedPreferences next = raw.getSharedPreferences(name + suffix(current) + mode, Context.MODE_PRIVATE);
                if (next.getAll().isEmpty() && !old.getAll().isEmpty()) { SharedPreferences.Editor editor = next.edit(); copy(old, editor); editor.apply(); }
                old.edit().clear().apply();
            }
        }
    }

    public static boolean work(Context context) { return work(context, null); }
    public static boolean work(Context context, String uuid) {
        return options(context, uuid).getBoolean("work", options(context).getBoolean("work", false));
    }
    public static boolean viewOnly(Context context) { return viewOnly(context, null); }
    public static boolean viewOnly(Context context, String uuid) {
        return options(context, uuid).getBoolean("viewOnly", options(context).getBoolean("viewOnly", false));
    }
    /** «Звук»: start sessions with sound; the global choice is the default of each computer. */
    public static boolean startAudio(Context context, String uuid) {
        return options(context, uuid).getBoolean("startAudio", options(context).getBoolean("startAudio", true));
    }
    @SuppressWarnings("unchecked")
    private static void copy(SharedPreferences source, SharedPreferences.Editor editor) {
        for (Map.Entry<String, ?> entry : source.getAll().entrySet()) {
            Object value = entry.getValue(); String key = entry.getKey();
            if (value instanceof String) editor.putString(key, (String) value);
            else if (value instanceof Boolean) editor.putBoolean(key, (Boolean) value);
            else if (value instanceof Integer) editor.putInt(key, (Integer) value);
            else if (value instanceof Long) editor.putLong(key, (Long) value);
            else if (value instanceof Float) editor.putFloat(key, (Float) value);
            else if (value instanceof Set) editor.putStringSet(key, new HashSet<>((Set<String>) value));
        }
    }
    private static synchronized SharedPreferences global(Context context, boolean work) {
        Context raw = storage(context);
        SharedPreferences full = PreferenceManager.getDefaultSharedPreferences(raw);
        if (!work) return full;
        SharedPreferences profile = raw.getSharedPreferences("BeamWorkProfile", Context.MODE_PRIVATE);
        if (!profile.getBoolean("beam_initialized", false)) {
            SharedPreferences.Editor editor = profile.edit(); copy(full, editor);
            editor.putString("list_resolution", "1920x1080").putString("list_fps", "60")
                    .putInt("seekbar_bitrate_kbps", 20000).putBoolean("checkbox_enable_hdr", false)
                    .putBoolean("checkbox_disable_warnings", true).putBoolean("beam_initialized", true).commit();
        }
        return profile;
    }
    public static synchronized SharedPreferences preferences(Context context, String uuid) {
        boolean selected = work(context, uuid);
        SharedPreferences defaults = global(context, selected);
        String scope = suffix(uuid);
        if (scope.isEmpty()) return defaults;
        SharedPreferences profile = storage(context).getSharedPreferences("BeamProfile" + scope + (selected ? "_work" : "_full"), Context.MODE_PRIVATE);
        if (!profile.getBoolean("beam_initialized", false)) {
            SharedPreferences.Editor editor = profile.edit(); copy(defaults, editor);
            editor.putBoolean("beam_initialized", true).commit();
            SharedPreferences choices = options(context, uuid);
            if (!choices.contains("work")) choices.edit().putBoolean("work", selected).putBoolean("viewOnly", viewOnly(context, uuid)).commit();
        }
        return profile;
    }
    public static Context context(Context original) { return context(original, null); }
    public static Context context(Context original, String uuid) {
        String defaultName = original.getPackageName() + "_preferences";
        SharedPreferences selected = preferences(original, uuid);
        return new ContextWrapper(original) {
            @Override public SharedPreferences getSharedPreferences(String name, int mode) {
                return defaultName.equals(name) ? selected : super.getSharedPreferences(name, mode);
            }
        };
    }
    public static void toolbar(Activity activity) {
        LinearLayout root = activity.findViewById(R.id.beamControls);
        if (root != null) controls(activity, root, null, true);
    }
    public static void controls(Activity activity, LinearLayout root, String uuid, boolean canControl) {
        root.removeAllViews();
        SharedPreferences prefs = preferences(activity, uuid);
        RadioGroup group = new RadioGroup(activity); group.setOrientation(LinearLayout.HORIZONTAL);
        RadioButton full = new RadioButton(activity); full.setText(R.string.beam_full); full.setId(android.view.View.generateViewId());
        RadioButton work = new RadioButton(activity); work.setText(R.string.beam_work); work.setId(android.view.View.generateViewId());
        // Android 5 loses LinearLayout's weight when RadioGroup converts generic parameters.
        group.addView(full, new RadioGroup.LayoutParams(0, -2, 1)); group.addView(work, new RadioGroup.LayoutParams(0, -2, 1));
        group.check(work(activity, uuid) ? work.getId() : full.getId()); root.addView(group, new LinearLayout.LayoutParams(-1, -2));
        LinearLayout modes = new LinearLayout(activity);
        boolean narrow = activity.getResources().getConfiguration().screenWidthDp < 480;
        modes.setOrientation(narrow ? LinearLayout.VERTICAL : LinearLayout.HORIZONTAL);
        Switch view = new Switch(activity); view.setText(R.string.beam_view_only); view.setChecked(!canControl || viewOnly(activity, uuid)); view.setEnabled(canControl);
        Switch stretch = new Switch(activity); stretch.setText(R.string.beam_stretch); stretch.setChecked(prefs.getBoolean("checkbox_stretch_video", false));
        Switch sound = new Switch(activity); sound.setText(R.string.beam_sound); sound.setChecked(startAudio(activity, uuid));
        modes.addView(view, narrow ? new LinearLayout.LayoutParams(-1, -2) : new LinearLayout.LayoutParams(0, -2, 1));
        modes.addView(stretch, narrow ? new LinearLayout.LayoutParams(-1, -2) : new LinearLayout.LayoutParams(0, -2, 1));
        modes.addView(sound, narrow ? new LinearLayout.LayoutParams(-1, -2) : new LinearLayout.LayoutParams(0, -2, 1));
        root.addView(modes, new LinearLayout.LayoutParams(-1, -2));
        view.setOnCheckedChangeListener((button, checked) -> options(activity, uuid).edit().putBoolean("viewOnly", checked).apply());
        stretch.setOnCheckedChangeListener((button, checked) -> prefs.edit().putBoolean("checkbox_stretch_video", checked).apply());
        sound.setOnCheckedChangeListener((button, checked) -> options(activity, uuid).edit().putBoolean("startAudio", checked).apply());
        group.setOnCheckedChangeListener((buttons, id) -> {
            options(activity, uuid).edit().putBoolean("work", id == work.getId()).apply(); controls(activity, root, uuid, canControl);
        });
    }
}
