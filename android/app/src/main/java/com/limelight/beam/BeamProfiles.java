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
import java.util.Map;

/** Separate preference stores, including the original codec/input/quality settings. */
public final class BeamProfiles {
    private BeamProfiles() {}
    public static SharedPreferences options(Context context) { return context.getSharedPreferences("BeamOptions", Context.MODE_PRIVATE); }
    public static boolean work(Context context) { return options(context).getBoolean("work", false); }
    public static boolean viewOnly(Context context) { return options(context).getBoolean("viewOnly", false); }
    public static Context context(Context original) {
        if (!work(original)) return original;
        String defaultName = original.getPackageName() + "_preferences";
        SharedPreferences work = original.getSharedPreferences("BeamWorkProfile", Context.MODE_PRIVATE);
        if (!work.getBoolean("beam_initialized", false)) {
            SharedPreferences.Editor editor = work.edit();
            for (Map.Entry<String, ?> entry : PreferenceManager.getDefaultSharedPreferences(original).getAll().entrySet()) {
                Object value = entry.getValue(); String key = entry.getKey();
                if (value instanceof String) editor.putString(key, (String) value);
                else if (value instanceof Boolean) editor.putBoolean(key, (Boolean) value);
                else if (value instanceof Integer) editor.putInt(key, (Integer) value);
                else if (value instanceof Long) editor.putLong(key, (Long) value);
                else if (value instanceof Float) editor.putFloat(key, (Float) value);
            }
            editor.putString("list_resolution", "1920x1080").putString("list_fps", "60")
                    .putInt("seekbar_bitrate_kbps", 20000).putBoolean("checkbox_enable_hdr", false)
                    .putBoolean("checkbox_disable_warnings", true).putBoolean("beam_initialized", true).commit();
        }
        return new ContextWrapper(original) {
            @Override public SharedPreferences getSharedPreferences(String name, int mode) {
                return defaultName.equals(name) ? work : super.getSharedPreferences(name, mode);
            }
        };
    }

    public static void toolbar(Activity activity) {
        LinearLayout root = activity.findViewById(R.id.beamControls);
        if (root == null) return;
        root.removeAllViews();
        RadioGroup group = new RadioGroup(activity); group.setOrientation(LinearLayout.HORIZONTAL);
        RadioButton full = new RadioButton(activity); full.setText(R.string.beam_full); full.setId(android.view.View.generateViewId());
        RadioButton work = new RadioButton(activity); work.setText(R.string.beam_work); work.setId(android.view.View.generateViewId());
        group.addView(full,new LinearLayout.LayoutParams(0,-2,1)); group.addView(work,new LinearLayout.LayoutParams(0,-2,1)); group.check(work(activity) ? work.getId() : full.getId());
        root.addView(group,new LinearLayout.LayoutParams(-1,-2));
        LinearLayout modes = new LinearLayout(activity);
        Switch view = new Switch(activity); view.setText(R.string.beam_view_only); view.setChecked(viewOnly(activity));
        Switch stretch = new Switch(activity); stretch.setText(R.string.beam_stretch);
        SharedPreferences prefs = PreferenceManager.getDefaultSharedPreferences(context(activity));
        stretch.setChecked(prefs.getBoolean("checkbox_stretch_video", false));
        modes.addView(view, new LinearLayout.LayoutParams(0, -2, 1)); modes.addView(stretch, new LinearLayout.LayoutParams(0, -2, 1));
        root.addView(modes,new LinearLayout.LayoutParams(-1,-2));
        view.setOnCheckedChangeListener((button, checked) -> options(activity).edit().putBoolean("viewOnly", checked).apply());
        stretch.setOnCheckedChangeListener((button, checked) -> prefs.edit().putBoolean("checkbox_stretch_video", checked).apply());
        group.setOnCheckedChangeListener((buttons, id) -> {
            options(activity).edit().putBoolean("work", id == work.getId()).apply();
            toolbar(activity);
        });
    }
}
