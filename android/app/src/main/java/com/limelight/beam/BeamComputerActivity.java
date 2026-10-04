package com.limelight.beam;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ComponentName;
import android.content.Intent;
import android.content.ServiceConnection;
import android.os.Bundle;
import android.os.IBinder;
import android.text.InputType;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;
import com.limelight.Game;
import com.limelight.R;
import com.limelight.binding.PlatformBinding;
import com.limelight.computers.ComputerManagerService;
import com.limelight.nvstream.http.ComputerDetails;
import com.limelight.nvstream.http.NvApp;
import com.limelight.nvstream.http.PairingManager;
import com.limelight.utils.ServerHelper;
import com.limelight.utils.UiHelper;
import java.util.Arrays;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/** Beam account and screen selection, with ordinary focusable controls for TV remotes. */
public final class BeamComputerActivity extends Activity {
    public static final String UUID_EXTRA = "BeamComputerUUID";
    private final ExecutorService worker = Executors.newSingleThreadExecutor();
    private ComputerManagerService.ComputerManagerBinder manager;
    private ComputerDetails pc;
    private BeamApi api;
    private LinearLayout content;
    private TextView status;
    private boolean busy, bound;
    private final ServiceConnection binding = new ServiceConnection() {
        public void onServiceConnected(ComponentName name, IBinder binder) {
            manager = (ComputerManagerService.ComputerManagerBinder) binder;
            pc = manager.getComputer(getIntent().getStringExtra(UUID_EXTRA));
            if (pc == null) { finish(); return; }
            setTitle(pc.name);
            if ((pc.pairState != PairingManager.PairState.PAIRED && !getIntent().getBooleanExtra("BeamNewPair", false)) || getIntent().getBooleanExtra("BeamLogin", false)) showLogin();
            else refresh();
        }
        public void onServiceDisconnected(ComponentName name) { manager = null; }
    };

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state); UiHelper.setLocale(this);
        ScrollView scroll = new ScrollView(this);
        content = new LinearLayout(this); content.setOrientation(LinearLayout.VERTICAL);
        int padding = (int) (20 * getResources().getDisplayMetrics().density); content.setPadding(padding, padding, padding, padding);
        scroll.addView(content); setContentView(scroll); UiHelper.notifyNewRootView(this); UiHelper.applyStatusBarPadding(scroll);
        status = new TextView(this); status.setTextSize(18); content.addView(status);
        status.setText(R.string.beam_loading);
        bound = bindService(new Intent(this, ComputerManagerService.class), binding, BIND_AUTO_CREATE);
    }
    private void button(String label, Runnable action) {
        Button button = new Button(this); button.setText(label); content.addView(button, new LinearLayout.LayoutParams(-1, -2));
        button.setOnClickListener(view -> { if (!busy) action.run(); });
    }
    private void clear() { content.removeAllViews(); content.addView(status); }
    private void showLogin() {
        clear(); status.setText(R.string.beam_login_description);
        EditText user = new EditText(this); user.setHint(R.string.beam_username); user.setSingleLine(true);
        user.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD);
        EditText password = new EditText(this); password.setHint(R.string.beam_password); password.setSingleLine(true);
        password.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD);
        password.setSaveEnabled(false); password.setFreezesText(false);
        if (android.os.Build.VERSION.SDK_INT >= 26) password.setImportantForAutofill(android.view.View.IMPORTANT_FOR_AUTOFILL_NO);
        content.addView(user); content.addView(password);
        button(getString(R.string.beam_login), () -> {
            String account = user.getText().toString().trim();
            char[] secret = new char[password.length()]; password.getText().getChars(0, password.length(), secret, 0); password.getText().clear();
            if (account.isEmpty() || secret.length == 0) { Arrays.fill(secret, '\0'); status.setText(R.string.beam_login_empty); return; }
            busy = true; status.setText(R.string.beam_loading);
            worker.execute(() -> {
                try {
                    if (api != null) api.close();
                    api = new BeamApi(new ComputerDetails(pc), PlatformBinding.getCryptoProvider(this));
                    java.security.cert.X509Certificate certificate = api.login(account, secret);
                    if (manager == null) throw new java.io.IOException("Служба клиента остановлена");
                    manager.storeBeamCertificate(pc.uuid, certificate);
                    pc.serverCert = certificate; pc.pairState = PairingManager.PairState.PAIRED;
                    runOnUiThread(() -> { busy = false; if (!isFinishing() && !isDestroyed()) refresh(); });
                } catch (Exception e) { error(e); }
                finally { Arrays.fill(secret, '\0'); }
            });
        });
        button(getString(R.string.beam_back), this::finish);
    }
    private void refresh() {
        if (busy) return;
        busy = true; status.setText(R.string.beam_loading);
        worker.execute(() -> {
            try {
                if (api != null) api.close();
                api = new BeamApi(new ComputerDetails(pc), PlatformBinding.getCryptoProvider(this));
                String info = api.serverInfo();
                boolean canControl = "1".equals(BeamApi.tag(info, "BeamControl"));
                String account = BeamApi.tag(info, "BeamUser");
                pc.pairState = PairingManager.PairState.PAIRED; pc.beamServer = true; pc.beamCanControl = canControl; pc.beamUser = account;
                java.util.List<BeamApi.Screen> screens = api.screens();
                runOnUiThread(() -> {
                    busy = false; if (isFinishing() || isDestroyed()) return;
                    clear(); status.setText(pc.name + " · " + account + "\n" + getString(canControl ? R.string.beam_control : R.string.beam_view_only));
                    TextView hint = new TextView(this); hint.setText(R.string.beam_screen_hint); content.addView(hint);
                    for (BeamApi.Screen screen : screens) button(screen.title + "\n" + screen.description(), () -> {
                        Intent intent = ServerHelper.createStartIntent(this, new NvApp(screen.title, screen.id, screen.hdr), pc, manager);
                        intent.putExtra("BeamSession", true); intent.putExtra("BeamCanControl", canControl);
                        intent.putExtra("BeamViewOnly", !canControl || BeamProfiles.viewOnly(this));
                        startActivity(intent);
                    });
                    if (screens.isEmpty()) status.append("\n" + getString(R.string.beam_no_screens));
                    button(getString(R.string.beam_refresh), this::refresh);
                    button(getString(R.string.beam_change_account), this::showLogin);
                    button(getString(R.string.beam_logout), () -> new AlertDialog.Builder(this).setMessage(R.string.beam_logout_question)
                            .setNegativeButton(android.R.string.cancel, null).setPositiveButton(R.string.beam_logout, (d, w) -> logout()).show());
                });
            } catch (Exception e) { error(e); }
        });
    }
    private void logout() {
        busy = true;
        worker.execute(() -> { try { api.logout(); manager.invalidateStateForComputer(pc.uuid); runOnUiThread(this::finish); } catch (Exception e) { error(e); } });
    }
    private void error(Exception error) {
        String message = error.getMessage() == null ? getString(R.string.beam_request_failed) : error.getMessage();
        runOnUiThread(() -> { busy = false; if (!isFinishing() && !isDestroyed()) { status.setText(message); Toast.makeText(this, message, Toast.LENGTH_LONG).show(); } });
    }
    @Override protected void onDestroy() {
        if (api != null) api.close(); worker.shutdownNow(); if (bound) unbindService(binding); super.onDestroy();
    }
}
