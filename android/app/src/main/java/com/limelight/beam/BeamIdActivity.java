package com.limelight.beam;

import android.app.Activity;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.graphics.Color;
import android.net.VpnService;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.SystemClock;
import android.view.Gravity;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.TextView;
import com.limelight.computers.ComputerManagerService;
import com.limelight.nvstream.http.ComputerDetails;
import com.limelight.utils.UiHelper;
import org.json.JSONObject;
import java.util.List;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * Connects to a computer by its Beam ID: joins the host's EasyTier network (Android asks
 * for the VPN permission once), waits until the host answers, adds it and opens sign-in.
 */
public final class BeamIdActivity extends Activity {
    public static final String EXTRA_ID = "BeamId";
    private static final String IDS = "beam_ids";
    private static final long SEARCH_MS = 90000;
    private final Handler ui = new Handler(Looper.getMainLooper());
    private final ExecutorService worker = Executors.newSingleThreadExecutor();
    private BeamId id;
    private TextView status;
    private ProgressBar spinner;
    private Button action;
    private ComputerManagerService.ComputerManagerBinder manager;
    private boolean bound, requesting, searching, done, ownNetwork, sawActive;
    private long started;
    private final ServiceConnection binding = new ServiceConnection() {
        public void onServiceConnected(ComponentName name, IBinder binder) { manager = (ComputerManagerService.ComputerManagerBinder) binder; }
        public void onServiceDisconnected(ComponentName name) { manager = null; }
    };
    private final Runnable poll = this::poll;

    /** The ID remembered for a host address after a connection, or null. */
    public static String idFor(Context context, String host) {
        return host == null ? null : context.getSharedPreferences(IDS, MODE_PRIVATE).getString(host, null);
    }

    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved); UiHelper.setLocale(this);
        id = BeamId.parse(getIntent().getStringExtra(EXTRA_ID));
        if (id == null) { finish(); return; }
        setTitle("Beam · " + id.formatted());
        ScrollView scroll = new ScrollView(this); scroll.setBackgroundColor(Color.rgb(16, 20, 29)); scroll.setFillViewport(true);
        LinearLayout form = new LinearLayout(this); form.setOrientation(LinearLayout.VERTICAL); form.setGravity(Gravity.CENTER_HORIZONTAL);
        int padding = BeamUi.dp(this, 24); form.setPadding(padding, padding, padding, padding);
        scroll.addView(form); setContentView(scroll); UiHelper.applyStatusBarPadding(scroll);
        form.addView(BeamUi.text(this, "Подключение по ID", 18), BeamUi.row(this));
        TextView number = BeamUi.text(this, id.formatted(), 34); number.setTextColor(Color.WHITE);
        number.setTypeface(android.graphics.Typeface.DEFAULT_BOLD); form.addView(number, BeamUi.row(this));
        spinner = new ProgressBar(this); form.addView(spinner, BeamUi.row(this));
        status = BeamUi.text(this, "Готовим подключение…", 17); form.addView(status, BeamUi.row(this));
        action = BeamUi.button(this, "Отмена"); form.addView(action, BeamUi.row(this));
        action.setOnClickListener(v -> { if (searching || requesting) cancel(); else if (!done) begin(); else finish(); });
        form.addView(BeamUi.text(this, "ID — адрес компьютера, а не пароль: после соединения нужен вход пользователя Beam. Сеть работает только для Beam и выключается кнопкой в уведомлении.", 14), BeamUi.row(this));
        bound = bindService(new Intent(this, ComputerManagerService.class), binding, BIND_AUTO_CREATE);
        action.requestFocus();
        begin();
    }

    private void begin() {
        done = false; searching = true; spinner.setVisibility(android.view.View.VISIBLE); action.setText("Отмена");
        if (Build.VERSION.SDK_INT < 24) { fail("Подключение по ID требует Android 7.0 или новее. Добавьте компьютер по адресу или через внешний VPN."); return; }
        status.setText("Готовим подключение…");
        worker.execute(() -> {
            List<String> peers = BeamNodeCatalog.candidates(this);
            ui.post(() -> { if (searching && !isFinishing()) switchNetwork(peers, SystemClock.elapsedRealtime() + 10000); });
        });
    }

    private void switchNetwork(List<String> peers, long deadline) {
        if (BeamEasyTierService.active()) {
            String current = null;
            try { current = BeamEasyTierProfile.load(this).network; } catch (Exception ignored) {}
            if (id.network.equals(current) && !BeamEasyTierService.state().optBoolean("stopping")) { started = SystemClock.elapsedRealtime(); poll(); return; }
            // One Beam network at a time: the previous one stops first.
            BeamEasyTierService.requestStop(this);
            if (SystemClock.elapsedRealtime() > deadline) { fail("Предыдущая сеть Beam не отключилась. Отключите её в уведомлении и повторите."); return; }
            status.setText("Отключаем предыдущую сеть Beam…");
            ui.postDelayed(() -> { if (searching) switchNetwork(peers, deadline); }, 300);
            return;
        }
        if (!BeamEasyTierProfile.saveId(this, id, peers)) { fail("Не удалось сохранить настройки сети."); return; }
        Intent permission = VpnService.prepare(this);
        if (permission != null) {
            requesting = true; status.setText("Разрешите Beam подключение VPN. Сеть используется только для Beam, остальные приложения работают как обычно.");
            try { startActivityForResult(permission, 2101); } catch (android.content.ActivityNotFoundException missing) { requesting = false; fail("Это устройство не разрешает VPN-подключения."); }
        } else startNetwork();
    }

    private void startNetwork() {
        Intent service = new Intent(this, BeamEasyTierService.class).setAction("io.beam.android.EASYTIER_START");
        if (Build.VERSION.SDK_INT >= 26) startForegroundService(service); else startService(service);
        ownNetwork = true; sawActive = false; started = SystemClock.elapsedRealtime();
        status.setText("Запускаем сеть Beam…");
        ui.postDelayed(poll, 500);
    }

    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request != 2101) return;
        requesting = false;
        if (result == RESULT_OK && searching) startNetwork();
        else fail("Без разрешения VPN подключиться по ID нельзя. В локальной сети компьютер можно добавить по адресу.");
    }

    private void poll() {
        if (!searching) return;
        JSONObject state = BeamEasyTierService.state();
        boolean active = BeamEasyTierService.active();
        // The shared state may still hold the error of an earlier attempt until this run starts.
        if (active) sawActive = true;
        if (!active && sawActive && state.has("error")) { fail(state.optString("error")); return; }
        if (active && state.optBoolean("ready") && state.optBoolean("server_connected") && id.serverAddress().equals(state.optString("address"))) {
            found(state.optBoolean("direct")); return;
        }
        if (SystemClock.elapsedRealtime() - started > SEARCH_MS) {
            if (ownNetwork) BeamEasyTierService.requestStop(this);
            fail("Компьютер с ID " + id.formatted() + " не ответил. Проверьте ID и что на нём включена сеть в разделе «Интернет» панели Beam.");
            return;
        }
        status.setText(!active || !state.optBoolean("ready") ? "Запускаем сеть Beam…" : "Ищем компьютер через общие узлы. Обычно это занимает до минуты.");
        ui.postDelayed(poll, 500);
    }

    private void found(boolean direct) {
        searching = false;
        status.setText("Компьютер найден: " + (direct ? "прямое P2P" : "через ретранслятор") + ". Подключаемся…");
        // Remember the ID so an offline card can reconnect without typing it again.
        getSharedPreferences(IDS, MODE_PRIVATE).edit().putString(id.serverIp(), id.formatted()).apply();
        worker.execute(() -> {
            ComputerDetails details = new ComputerDetails();
            details.manualAddress = new ComputerDetails.AddressTuple(id.serverIp(), id.port);
            boolean added = false;
            try {
                for (int i = 0; i < 50 && manager == null; i++) Thread.sleep(100);
                ComputerManagerService.ComputerManagerBinder service = manager;
                added = service != null && service.addComputerBlocking(details);
            } catch (InterruptedException interrupted) { return; }
            boolean success = added && details.uuid != null;
            ui.post(() -> {
                if (isFinishing()) return;
                if (!success) { fail("Сеть подключена, но сервер Beam не ответил. Проверьте, что он запущен, и повторите."); return; }
                done = true;
                startActivity(new Intent(this, BeamComputerActivity.class).putExtra(BeamComputerActivity.UUID_EXTRA, details.uuid));
                finish();
            });
        });
    }

    private void fail(String message) {
        searching = false; requesting = false; done = false; ui.removeCallbacks(poll);
        spinner.setVisibility(android.view.View.GONE); status.setText(message); action.setText("Повторить");
    }

    private void cancel() {
        searching = false; ui.removeCallbacks(poll);
        // Never leave a network running for a computer that did not answer.
        if (ownNetwork) BeamEasyTierService.requestStop(this);
        finish();
    }

    @Override public void onBackPressed() { if (searching || requesting) cancel(); else super.onBackPressed(); }
    @Override protected void onDestroy() {
        ui.removeCallbacksAndMessages(null); worker.shutdownNow();
        if (bound) unbindService(binding);
        super.onDestroy();
    }
}
