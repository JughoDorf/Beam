package com.limelight.beam;

import android.app.Activity;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.os.Build;
import android.widget.Toast;
import com.limelight.BuildConfig;
import com.limelight.R;
import com.limelight.preferences.PreferenceConfiguration;
import java.util.Locale;

/** Explicit copy only. No account, address, password, certificate or pairing material. */
public final class BeamDiagnostics {
    private BeamDiagnostics() {}
    public static String report(Activity activity, String uuid, String statistics, String errorCode) {
        PreferenceConfiguration prefs = PreferenceConfiguration.readPreferences(BeamProfiles.context(activity, uuid));
        StringBuilder text = new StringBuilder("Beam Android ").append(BuildConfig.VERSION_NAME)
                .append("\nAndroid ").append(Build.VERSION.RELEASE).append(" / API ").append(Build.VERSION.SDK_INT)
                .append("\nDevice: ").append(Build.MANUFACTURER).append(' ').append(Build.MODEL)
                .append("\nProfile: ").append(BeamProfiles.work(activity, uuid) ? "Work" : "Full")
                .append("\nVideo: ").append(prefs.width).append('x').append(prefs.height)
                .append(" / ").append(prefs.fps).append(" FPS / ").append(prefs.bitrate).append(" kbps")
                .append("\nClient display: ").append(String.format(Locale.US, "%.2f Hz", activity.getWindowManager().getDefaultDisplay().getRefreshRate()))
                .append("\nProfile view only: ").append(BeamProfiles.viewOnly(activity, uuid))
                .append("\nStretch: ").append(prefs.stretchVideo);
        if (errorCode != null) text.append("\nControl request: ").append(errorCode);
        if (statistics != null && !statistics.isEmpty()) text.append("\n\n").append(statistics, 0, Math.min(statistics.length(), 8192));
        return text.toString();
    }
    public static void copy(Activity activity, String uuid, String statistics, String errorCode) {
        ClipboardManager clipboard = (ClipboardManager) activity.getSystemService(Context.CLIPBOARD_SERVICE);
        clipboard.setPrimaryClip(ClipData.newPlainText("Beam diagnostics", report(activity, uuid, statistics, errorCode)));
        Toast.makeText(activity, R.string.beam_report_copied, Toast.LENGTH_LONG).show();
    }
}
