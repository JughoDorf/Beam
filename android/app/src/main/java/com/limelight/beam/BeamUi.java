package com.limelight.beam;

import android.app.Activity;
import android.graphics.Color;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.TextView;
import com.limelight.R;

/** Small native controls with the same visible focus on phones, tablets and TV. */
public final class BeamUi {
    private BeamUi() {}
    public static int dp(Activity activity, int value) { return Math.round(value * activity.getResources().getDisplayMetrics().density); }
    public static Button button(Activity activity, String label) {
        Button button = new Button(activity); button.setText(label); button.setAllCaps(false);
        button.setTextColor(Color.WHITE); button.setTextSize(16); button.setMinHeight(dp(activity, 52));
        button.setPadding(dp(activity, 16), dp(activity, 12), dp(activity, 16), dp(activity, 12));
        button.setBackgroundResource(R.drawable.beam_card);
        // Material's default button tint would recolor our focus border and dark background.
        button.setBackgroundTintList(null);
        return button;
    }
    public static LinearLayout.LayoutParams row(Activity activity) {
        LinearLayout.LayoutParams layout = new LinearLayout.LayoutParams(-1, -2);
        layout.topMargin = dp(activity, 8); return layout;
    }
    public static TextView text(Activity activity, String label, int size) {
        TextView text = new TextView(activity); text.setText(label); text.setTextSize(size); text.setTextColor(Color.rgb(206, 219, 240));
        return text;
    }
}
