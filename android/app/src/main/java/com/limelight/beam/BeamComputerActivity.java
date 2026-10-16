package com.limelight.beam;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ComponentName;
import android.content.Intent;
import android.content.ServiceConnection;
import android.graphics.Color;
import android.os.Bundle;
import android.os.IBinder;
import android.text.InputType;
import android.view.Gravity;
import android.view.View;
import android.view.inputmethod.EditorInfo;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import com.limelight.R;
import com.limelight.binding.PlatformBinding;
import com.limelight.computers.ComputerManagerService;
import com.limelight.nvstream.http.ComputerDetails;
import com.limelight.nvstream.http.NvApp;
import com.limelight.nvstream.http.PairingManager;
import com.limelight.preferences.StreamSettings;
import com.limelight.utils.ServerHelper;
import com.limelight.utils.UiHelper;
import java.util.Arrays;
import java.util.List;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/** Account, per-PC profiles and screens. Closed/background screens cannot commit stale requests. */
public final class BeamComputerActivity extends Activity {
    public static final String UUID_EXTRA = "BeamComputerUUID";
    private final ExecutorService worker = Executors.newSingleThreadExecutor();
    private final BeamTaskGate gate = new BeamTaskGate();
    private ComputerManagerService.ComputerManagerBinder manager;
    private ComputerDetails pc;
    private volatile BeamApi api;
    private LinearLayout content;
    private TextView status;
    private EditText userField, passwordField;
    private char[] pendingPassword;
    private String username = "", errorCode;
    private boolean busy, bound, foreground, loginMode;
    private AlertDialog confirmation;
    private final ServiceConnection binding = new ServiceConnection() {
        public void onServiceConnected(ComponentName name, IBinder binder) {
            manager = (ComputerManagerService.ComputerManagerBinder) binder;
            pc = manager.getComputer(getIntent().getStringExtra(UUID_EXTRA));
            if (pc == null) { finish(); return; }
            setTitle(pc.name);
            if (foreground) display();
        }
        public void onServiceDisconnected(ComponentName name) { manager = null; cancel(); }
    };
    @Override protected void onCreate(Bundle state) {
        super.onCreate(state); UiHelper.setLocale(this);
        loginMode = state == null ? getIntent().getBooleanExtra("BeamLogin", false) : state.getBoolean("login");
        if (state != null) username = state.getString("username", "");
        ScrollView scroll = new ScrollView(this); scroll.setBackgroundColor(Color.rgb(13, 17, 24)); scroll.setFillViewport(true);
        LinearLayout centered = new LinearLayout(this); centered.setOrientation(LinearLayout.VERTICAL); centered.setGravity(Gravity.CENTER_HORIZONTAL);
        content = new LinearLayout(this); content.setOrientation(LinearLayout.VERTICAL);
        int padding = BeamUi.dp(this, 20); content.setPadding(padding, padding, padding, padding);
        centered.addView(content, new LinearLayout.LayoutParams(-1, -2));
        centered.addOnLayoutChangeListener((view, l, t, r, b, ol, ot, or, ob) -> {
            int width = Math.min(centered.getWidth(), BeamUi.dp(this, 760));
            if (width > 0 && content.getLayoutParams().width != width) {
                content.getLayoutParams().width = width; content.requestLayout();
            }
        });
        scroll.addView(centered); setContentView(scroll); UiHelper.notifyNewRootView(this); UiHelper.applyStatusBarPadding(scroll);
        status = BeamUi.text(this, getString(R.string.beam_loading), 16); content.addView(status);
        bound = bindService(new Intent(this, ComputerManagerService.class), binding, BIND_AUTO_CREATE);
    }
    @Override protected void onStart() {
        super.onStart(); foreground = true; gate.open();
        if (pc != null && manager != null) display();
    }
    private void display() {
        if (loginMode || (pc.pairState != PairingManager.PairState.PAIRED && !getIntent().getBooleanExtra("BeamNewPair", false))) showLogin();
        else refresh();
    }
    private Button button(String label, Runnable action) {
        Button button = BeamUi.button(this, label); content.addView(button, BeamUi.row(this));
        button.setOnClickListener(view -> { if (!busy && foreground) action.run(); }); return button;
    }
    private void clear() {
        content.removeAllViews(); userField = passwordField = null;
        TextView heading = BeamUi.text(this, pc == null ? "Beam" : pc.name, 26); heading.setMaxLines(2);
        content.addView(heading, BeamUi.row(this)); content.addView(status, BeamUi.row(this));
    }
    private void showLogin() {
        loginMode = true; busy = false; clear(); status.setText(R.string.beam_login_description);
        userField = new EditText(this); userField.setHint(R.string.beam_username); userField.setSingleLine(true);
        userField.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD); userField.setText(username); userField.setSaveEnabled(false);
        passwordField = new EditText(this); passwordField.setHint(R.string.beam_password); passwordField.setSingleLine(true);
        passwordField.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD);
        passwordField.setSaveEnabled(false); passwordField.setFreezesText(false); passwordField.setImeOptions(EditorInfo.IME_ACTION_DONE);
        if (android.os.Build.VERSION.SDK_INT >= 26) passwordField.setImportantForAutofill(View.IMPORTANT_FOR_AUTOFILL_NO);
        for (EditText field : new EditText[]{userField, passwordField}) {
            field.setTextColor(Color.WHITE); field.setHintTextColor(Color.rgb(143, 164, 192)); content.addView(field, BeamUi.row(this));
        }
        Button submit = button(getString(R.string.beam_login), this::login);
        passwordField.setOnEditorActionListener((view, action, event) -> { if (action == EditorInfo.IME_ACTION_DONE) { submit.performClick(); return true; } return false; });
        button(getString(R.string.beam_back), this::finish);
    }
    private BeamApi openApi(int token) throws Exception {
        BeamApi next = new BeamApi(new ComputerDetails(pc), PlatformBinding.getCryptoProvider(this));
        BeamApi old = api; api = next; if (old != null) old.close();
        if (!gate.accepts(token)) { next.close(); throw new java.io.IOException("Cancelled"); }
        return next;
    }
    private void login() {
        username = userField.getText().toString().trim();
        char[] secret = new char[passwordField.length()]; passwordField.getText().getChars(0, secret.length, secret, 0); passwordField.getText().clear();
        if (username.isEmpty() || secret.length == 0) { Arrays.fill(secret, '\0'); status.setText(R.string.beam_login_empty); return; }
        String account = username; pendingPassword = secret; busy = true; int token = gate.next(); status.setText(R.string.beam_loading);
        worker.execute(() -> {
            try {
                java.security.cert.X509Certificate certificate = openApi(token).login(account, secret);
                runOnUiThread(() -> {
                    if (!gate.accepts(token) || manager == null || isFinishing()) return;
                    try {
                        manager.storeBeamCertificate(pc.uuid, certificate); pc.serverCert = certificate; pc.pairState = PairingManager.PairState.PAIRED;
                        loginMode = false; busy = false; refresh();
                    } catch (java.io.IOException error) { error(token, error); }
                });
            } catch (Exception error) { error(token, error); }
            finally { Arrays.fill(secret, '\0'); }
        });
    }
    private void refresh() {
        if (busy || !foreground || manager == null) return;
        busy = true; int token = gate.next(); status.setText(R.string.beam_loading);
        worker.execute(() -> {
            try {
                BeamApi current = openApi(token); String info = current.serverInfo();
                String gamepadGrant = BeamApi.tag(info, "BeamGamepad");
                boolean canControl = "1".equals(BeamApi.tag(info, "BeamControl"));
                boolean canGamepad = gamepadGrant == null || gamepadGrant.isEmpty() ? canControl : "1".equals(gamepadGrant); String account = BeamApi.tag(info, "BeamUser");
                List<BeamApi.Screen> screens = current.screens();
                runOnUiThread(() -> {
                    if (!gate.accepts(token) || isFinishing()) return;
                    busy = false; errorCode = null; pc.pairState = PairingManager.PairState.PAIRED;
                    pc.beamServer = true; pc.beamCanControl = canControl; pc.beamCanGamepad = canGamepad; pc.beamUser = account;
                    clear(); status.setText(account + " · " + getString(canControl ? R.string.beam_control : R.string.beam_view_only));
                    LinearLayout controls = new LinearLayout(this); controls.setOrientation(LinearLayout.VERTICAL); content.addView(controls, BeamUi.row(this));
                    BeamProfiles.controls(this, controls, pc.uuid, canControl);
                    button(getString(R.string.beam_pc_settings), () -> startActivity(new Intent(this, StreamSettings.class)
                            .putExtra(BeamProfiles.UUID_EXTRA, pc.uuid).putExtra(BeamProfiles.NAME_EXTRA, pc.name)));
                    content.addView(BeamUi.text(this, getString(R.string.beam_screen_hint), 16), BeamUi.row(this));
                    int last = BeamProfiles.options(this, pc.uuid).getInt("lastScreen", -1);
                    for (BeamApi.Screen screen : screens) {
                        Button screenButton = button(screen.title + "\n" + screen.description() + (screen.id == last ? "\n" + getString(R.string.beam_last_screen) : ""), () -> {
                            BeamProfiles.options(this, pc.uuid).edit().putInt("lastScreen", screen.id).apply();
                            Intent intent = ServerHelper.createStartIntent(this, new NvApp(screen.title, screen.id, screen.hdr), pc, manager);
                            intent.putExtra("BeamCanGamepad", canGamepad);
                            intent.putExtra("BeamViewOnly", !canControl || BeamProfiles.viewOnly(this, pc.uuid)); startActivity(intent);
                        });
                        screenButton.setSelected(screen.id == last);
                    }
                    if (screens.isEmpty()) status.append("\n" + getString(R.string.beam_no_screens));
                    button(getString(R.string.beam_refresh), this::refresh);
                    button(getString(R.string.beam_diagnostics), () -> BeamDiagnostics.copy(this, pc.uuid, null, errorCode));
                    button(getString(R.string.beam_change_account), this::showLogin);
                    button(getString(R.string.beam_logout), () -> {
                        confirmation = new AlertDialog.Builder(this).setMessage(R.string.beam_logout_question)
                                .setNegativeButton(android.R.string.cancel, null).setPositiveButton(R.string.beam_logout, (d, w) -> logout()).show();
                    });
                });
            } catch (Exception error) { error(token, error); }
        });
    }
    private void logout() {
        busy = true; int token = gate.next(); BeamApi current = api;
        worker.execute(() -> {
            try { current.logout(); runOnUiThread(() -> {
                if (gate.accepts(token) && manager != null && !isFinishing()) { manager.invalidateStateForComputer(pc.uuid); finish(); }
            }); } catch (Exception error) { error(token, error); }
        });
    }
    private void error(int token, Exception error) {
        runOnUiThread(() -> {
            if (!gate.accepts(token) || isFinishing()) return;
            busy = false; errorCode = BeamErrors.code(error);
            if (loginMode) showLogin();
            else { clear(); button(getString(R.string.beam_retry), this::refresh); button(getString(R.string.beam_change_account), this::showLogin); button(getString(R.string.beam_back), this::finish); }
            status.setText(BeamErrors.message(error));
            button(getString(R.string.beam_diagnostics), () -> BeamDiagnostics.copy(this, pc.uuid, null, errorCode));
        });
    }
    private void cancel() {
        gate.close(); busy = false;
        if (api != null) api.close();
        if (pendingPassword != null) { Arrays.fill(pendingPassword, '\0'); pendingPassword = null; }
        if (passwordField != null) passwordField.getText().clear();
        if (userField != null) username = userField.getText().toString();
        if (confirmation != null) { confirmation.dismiss(); confirmation = null; }
    }
    @Override protected void onSaveInstanceState(Bundle state) {
        state.putBoolean("login", loginMode); state.putString("username", userField == null ? username : userField.getText().toString()); super.onSaveInstanceState(state);
    }
    @Override protected void onStop() { foreground = false; cancel(); super.onStop(); }
    @Override protected void onDestroy() { cancel(); worker.shutdownNow(); if (bound) unbindService(binding); super.onDestroy(); }
}
