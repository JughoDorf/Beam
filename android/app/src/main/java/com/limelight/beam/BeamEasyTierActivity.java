package com.limelight.beam;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Intent;
import android.graphics.Color;
import android.net.ConnectivityManager;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.net.VpnService;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import com.limelight.preferences.AddComputerManually;
import com.limelight.utils.UiHelper;
import org.json.JSONObject;

/** Native, scrollable and D-pad navigable setup on phones, tablets and Android TV. */
public final class BeamEasyTierActivity extends Activity {
    private final Handler ui = new Handler();
    private TextView status;
    private EditText invitation;
    private Button save, connect, stop, add;
    private boolean visible, requesting;
    private final Runnable refresh = new Runnable() {
        @Override public void run() { render(); if (visible) ui.postDelayed(this, 1000); }
    };
    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved); UiHelper.setLocale(this);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_SECURE);
        setTitle("Beam · Интернет");
        ScrollView scroll = new ScrollView(this);
        LinearLayout form = new LinearLayout(this); form.setOrientation(LinearLayout.VERTICAL);
        int padding = BeamUi.dp(this, 20); form.setPadding(padding, padding, padding, padding);
        scroll.setBackgroundColor(Color.rgb(16, 20, 29)); scroll.addView(form); setContentView(scroll);
        form.addView(BeamUi.text(this, "Интернет через EasyTier", 24), BeamUi.row(this));
        form.addView(BeamUi.text(this, "Проще всего подключиться по ID: на главном экране нажмите «+» и введите ID компьютера вместо адреса. Приглашение из «Интернет → EasyTier» веб-панели сервера нужно для сетей без ID.", 16), BeamUi.row(this));
        invitation = new EditText(this); invitation.setHint("beam-easytier:v1:…"); invitation.setTextColor(Color.WHITE);
        invitation.setHintTextColor(Color.LTGRAY); invitation.setMinLines(2); invitation.setMaxLines(4);
        invitation.setInputType(android.text.InputType.TYPE_CLASS_TEXT | android.text.InputType.TYPE_TEXT_FLAG_MULTI_LINE | android.text.InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
        if (Build.VERSION.SDK_INT >= 26) invitation.setImportantForAutofill(android.view.View.IMPORTANT_FOR_AUTOFILL_NO_EXCLUDE_DESCENDANTS);
        form.addView(invitation, BeamUi.row(this));
        save = BeamUi.button(this, "Импортировать приглашение"); form.addView(save, BeamUi.row(this));
        status = BeamUi.text(this, "Сеть отключена", 17); form.addView(status, BeamUi.row(this));
        connect = BeamUi.button(this, "Подключить сеть"); form.addView(connect, BeamUi.row(this));
        stop = BeamUi.button(this, "Отключить сеть"); form.addView(stop, BeamUi.row(this));
        add = BeamUi.button(this, "Добавить сервер в Beam"); form.addView(add, BeamUi.row(this));
        save.setFocusableInTouchMode(true); connect.setFocusableInTouchMode(true);
        form.addView(BeamUi.text(this, "Сеть обслуживает только Beam. Остальные приложения используют обычное подключение. Android разрешает один VPN: подключение Beam может отключить другой VPN. Приглашение содержит ключ сети; передавайте его только своим устройствам. Видео и права пользователей работают как при обычном подключении.", 14), BeamUi.row(this));
        save.setOnClickListener(v -> {
            if (BeamEasyTierService.active()) return;
            try {
                String value = invitation.getText().toString().trim(); new BeamEasyTierProfile(value);
                if (!BeamEasyTierProfile.saveInvitation(this, value)) throw new IllegalStateException();
                invitation.setText(""); invitation.clearFocus();
                ((android.view.inputmethod.InputMethodManager)getSystemService(INPUT_METHOD_SERVICE)).hideSoftInputFromWindow(invitation.getWindowToken(), 0);
                render(); (connect.isEnabled() ? connect : save).requestFocus();
            } catch (Exception invalid) { new AlertDialog.Builder(this).setMessage("Приглашение недействительно. Скопируйте его заново из веб-панели сервера.").setPositiveButton("ОК", null).show(); }
        });
        connect.setOnClickListener(v -> {
            if (BeamEasyTierService.active() || requesting) return;
            ConnectivityManager manager = (ConnectivityManager) getSystemService(CONNECTIVITY_SERVICE);
            boolean vpn = false;
            for (Network network : manager.getAllNetworks()) {
                NetworkCapabilities caps = manager.getNetworkCapabilities(network);
                if (caps != null && caps.hasTransport(NetworkCapabilities.TRANSPORT_VPN)) vpn = true;
            }
            if (vpn) new AlertDialog.Builder(this).setMessage("Подключение Beam заменит работающий VPN на этом устройстве. Продолжить?")
                    .setNegativeButton("Отмена", null).setPositiveButton("Подключить", (d, w) -> prepare()).show();
            else prepare();
        });
        stop.setOnClickListener(v -> BeamEasyTierService.requestStop(this));
        add.setOnClickListener(v -> {
            JSONObject state = BeamEasyTierService.state();
            if (state.optBoolean("ready") && state.optBoolean("server_connected"))
                startActivity(new Intent(this, AddComputerManually.class).putExtra("BeamAddress", state.optString("address")));
        });
    }
    private void prepare() {
        try {
            BeamEasyTierProfile.load(this);
            Intent permission = VpnService.prepare(this);
            if (permission != null) { requesting = true; startActivityForResult(permission, 2100); }
            else start();
        } catch (Exception invalid) { status.setText("Сначала импортируйте приглашение. На этом устройстве также должна быть разрешена работа VPN."); }
    }
    private void start() {
        Intent service = new Intent(this, BeamEasyTierService.class).setAction("io.beam.android.EASYTIER_START");
        if (Build.VERSION.SDK_INT >= 26) startForegroundService(service); else startService(service);
        render();
    }
    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request == 2100) { requesting = false; if (result == RESULT_OK) start(); }
    }
    private void render() {
        JSONObject state = BeamEasyTierService.state(); boolean active = BeamEasyTierService.active(); boolean configured; BeamId id = null;
        try { id = BeamEasyTierProfile.load(this).id; configured = true; } catch (Exception missing) { configured = false; }
        save.setEnabled(!active); invitation.setEnabled(!active);
        connect.setEnabled(Build.VERSION.SDK_INT >= 24 && configured && !active && !requesting); stop.setEnabled(active);
        add.setEnabled(active && state.optBoolean("ready") && state.optBoolean("server_connected"));
        String text = active ? (state.optBoolean("ready") ? (state.optBoolean("server_connected") ? (state.optBoolean("direct") ? "Прямое P2P" : "Через ретранслятор") : "Адаптер готов, ожидаем сервер") : "Подключаем сеть…") : (configured ? (id != null ? "Сеть отключена" : "Приглашение сохранено. Сеть отключена") : "Сначала импортируйте приглашение");
        if (state.optBoolean("stopping")) text = "Отключаем сеть…";
        if (id != null) text += "\nСеть компьютера с ID " + id.formatted();
        if (active && state.has("address")) text += "\nСервер: " + state.optString("address");
        if (active && !state.optString("ping").isEmpty()) text += "\nПинг: " + state.optString("ping") + " мс";
        if (active && !state.optString("transport").isEmpty()) text += "\nДоступные транспорты: " + state.optString("transport") + " · Потери проверочных пакетов: " + state.optString("probe_loss", "—");
        if (!active && state.has("error")) text += "\n" + state.optString("error");
        if (Build.VERSION.SDK_INT < 24) text = "EasyTier требует Android 7.0 или новее. Обычные подключения Beam и подключение через внешний VPN продолжают работать.";
        status.setText(text);
    }
    @Override protected void onResume() { super.onResume(); visible = true; ui.post(refresh); }
    @Override protected void onPause() { visible = false; ui.removeCallbacks(refresh); super.onPause(); }
}
