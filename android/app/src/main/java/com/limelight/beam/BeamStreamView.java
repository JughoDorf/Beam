package com.limelight.beam;

import android.content.Context;
import android.graphics.Rect;
import android.os.Build;
import android.text.InputType;
import android.util.AttributeSet;
import android.view.KeyEvent;
import android.view.WindowInsets;
import android.view.inputmethod.BaseInputConnection;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputConnection;
import android.view.inputmethod.InputMethodManager;

import com.limelight.ui.StreamView;

/** An IME editor only on request; rendering and physical input remain StreamView's. */
public class BeamStreamView extends StreamView {
    public interface KeyboardCallbacks { boolean key(KeyEvent event); }
    private KeyboardCallbacks keyboardCallbacks;
    private boolean keyboardSession, pendingShow;
    private int generation, attempts;

    public BeamStreamView(Context context) { super(context); }
    public BeamStreamView(Context context, AttributeSet attrs) { super(context, attrs); }
    public BeamStreamView(Context context, AttributeSet attrs, int style) { super(context, attrs, style); }
    public void setKeyboardCallbacks(KeyboardCallbacks callbacks) { keyboardCallbacks = callbacks; }

    public void showKeyboard() {
        removeCallbacks(showIme);
        keyboardSession = pendingShow = true; ++generation; attempts = 0;
        requestFocus();
        if (hasWindowFocus()) post(showIme);
    }

    public void toggleKeyboard() {
        if (pendingShow || keyboardVisible()) hideKeyboard(); else showKeyboard();
    }

    public void hideKeyboard() {
        pendingShow = keyboardSession = false; ++generation;
        removeCallbacks(showIme);
        InputMethodManager ime = (InputMethodManager) getContext().getSystemService(Context.INPUT_METHOD_SERVICE);
        if (ime != null) ime.hideSoftInputFromWindow(getWindowToken(), 0);
    }

    private boolean keyboardVisible() {
        if (Build.VERSION.SDK_INT >= 30) {
            WindowInsets insets = getRootWindowInsets();
            return insets != null && insets.isVisible(WindowInsets.Type.ime());
        }
        Rect visible = new Rect(); getWindowVisibleDisplayFrame(visible);
        return getRootView().getHeight() - visible.height() > getResources().getDisplayMetrics().density * 120;
    }

    private final Runnable showIme = new Runnable() {
        @Override public void run() {
            if (!pendingShow || !isAttachedToWindow() || !hasWindowFocus() || !hasFocus()) return;
            InputMethodManager ime = (InputMethodManager) getContext().getSystemService(Context.INPUT_METHOD_SERVICE);
            if (ime == null) { pendingShow = false; return; }
            // The menu was a separate window. Register this editor after our window regains focus.
            if (attempts == 0) ime.restartInput(BeamStreamView.this);
            boolean accepted = ime.showSoftInput(BeamStreamView.this, 0);
            if (Build.VERSION.SDK_INT >= 30 && getWindowInsetsController() != null)
                getWindowInsetsController().show(WindowInsets.Type.ime());
            if (accepted || ++attempts >= 3) pendingShow = false;
            else postDelayed(this, 100); // Bounded retry while the IME registers the new editor.
        }
    };

    @Override public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        removeCallbacks(showIme);
        if (focused && pendingShow) { requestFocus(); post(showIme); }
    }
    @Override protected void onDetachedFromWindow() { hideKeyboard(); super.onDetachedFromWindow(); }
    @Override public boolean onCheckIsTextEditor() { return keyboardSession; }

    @Override public InputConnection onCreateInputConnection(EditorInfo info) {
        if (!keyboardSession) return super.onCreateInputConnection(info);
        info.inputType = InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS;
        info.imeOptions = EditorInfo.IME_FLAG_NO_EXTRACT_UI | EditorInfo.IME_FLAG_NO_FULLSCREEN | EditorInfo.IME_ACTION_NONE;
        if (Build.VERSION.SDK_INT >= 26) info.imeOptions |= EditorInfo.IME_FLAG_NO_PERSONALIZED_LEARNING;
        info.initialSelStart = info.initialSelEnd = 0;
        final int editorGeneration = generation;
        // Fallback mode commits composition as key/text events and clears its small local buffer.
        return new BaseInputConnection(this, false) {
            @Override public boolean sendKeyEvent(KeyEvent event) {
                return keyboardSession && generation == editorGeneration && keyboardCallbacks != null && keyboardCallbacks.key(event);
            }
            @Override public boolean deleteSurroundingText(int before, int after) {
                if (before < 0 || after < 0 || before > 128 || after > 128) return false;
                if (getEditable().length() != 0) return super.deleteSurroundingText(before, after);
                for (int i = 0; i < before; ++i) deleteKey(KeyEvent.KEYCODE_DEL);
                for (int i = 0; i < after; ++i) deleteKey(KeyEvent.KEYCODE_FORWARD_DEL);
                return true;
            }
            @Override public boolean deleteSurroundingTextInCodePoints(int before, int after) {
                if (before < 0 || after < 0 || before > 128 || after > 128) return false;
                if (getEditable().length() != 0 && Build.VERSION.SDK_INT >= 24)
                    return super.deleteSurroundingTextInCodePoints(before, after);
                return deleteSurroundingText(before, after);
            }
            private void deleteKey(int code) {
                sendKeyEvent(new KeyEvent(KeyEvent.ACTION_DOWN, code));
                sendKeyEvent(new KeyEvent(KeyEvent.ACTION_UP, code));
            }
        };
    }
}
