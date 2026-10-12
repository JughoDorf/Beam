package com.limelight.beam;

import android.app.Activity;
import android.content.Context;
import android.view.KeyEvent;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputConnection;
import android.view.inputmethod.InputMethodManager;
import org.junit.After;
import org.junit.Before;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.robolectric.Robolectric;
import org.robolectric.RobolectricTestRunner;
import org.robolectric.android.controller.ActivityController;
import org.robolectric.annotation.Config;
import org.robolectric.Shadows;
import org.robolectric.shadows.ShadowLooper;
import java.util.concurrent.TimeUnit;
import java.util.ArrayList;
import java.util.List;
import static org.junit.Assert.*;

/** Actual framework InputConnection and window lifecycle, without a stream or server. */
@RunWith(RobolectricTestRunner.class)
@Config(sdk = {23, 36}, manifest = Config.NONE)
public class BeamKeyboardTest {
    private ActivityController<Activity> activity;
    private BeamStreamView view;
    private final List<KeyEvent> events = new ArrayList<>();
    @Before public void setup() {
        activity = Robolectric.buildActivity(Activity.class).setup();
        view = new BeamStreamView(activity.get());
        view.setFocusable(true); view.setFocusableInTouchMode(true);
        view.setKeyboardCallbacks(event -> { events.add(event); return true; });
        activity.get().setContentView(view);
        view.requestFocus();
        activity.windowFocusChanged(false);
    }
    @After public void cleanup() { activity.pause().stop().destroy(); }

    @Test public void menuClosingWaitsForWindowFocusAndExplicitlyShows() {
        assertFalse(view.onCheckIsTextEditor());
        InputMethodManager ime = (InputMethodManager) activity.get().getSystemService(Context.INPUT_METHOD_SERVICE);
        view.showKeyboard();
        ShadowLooper.idleMainLooper(500, TimeUnit.MILLISECONDS);
        assertTrue(view.onCheckIsTextEditor());
        assertFalse(Shadows.shadowOf(ime).isSoftInputVisible());
        activity.windowFocusChanged(true);
        ShadowLooper.idleMainLooper(500, TimeUnit.MILLISECONDS);
        assertTrue(Shadows.shadowOf(ime).isSoftInputVisible());
        view.hideKeyboard();
        assertFalse(view.onCheckIsTextEditor());
        assertFalse(Shadows.shadowOf(ime).isSoftInputVisible());
    }
    @Test public void compositionUnicodeDeletionAndEditorFlags() {
        view.showKeyboard();
        EditorInfo info = new EditorInfo();
        InputConnection input = view.onCreateInputConnection(info);
        assertNotNull(input);
        assertTrue((info.imeOptions & EditorInfo.IME_FLAG_NO_EXTRACT_UI) != 0);
        assertTrue((info.imeOptions & EditorInfo.IME_FLAG_NO_FULLSCREEN) != 0);
        input.setComposingText("прив", 1);
        assertTrue(events.isEmpty()); // Composition must not leak partial words to the PC.
        input.commitText("привет 🌍", 1);
        assertEquals(1, events.size());
        assertEquals("привет 🌍", events.get(0).getCharacters());
        assertEquals(KeyEvent.ACTION_MULTIPLE, events.get(0).getAction());
        events.clear();
        assertTrue(input.deleteSurroundingText(1, 0));
        assertEquals(2, events.size());
        assertEquals(KeyEvent.KEYCODE_DEL, events.get(0).getKeyCode());
        assertEquals(KeyEvent.ACTION_DOWN, events.get(0).getAction());
        assertEquals(KeyEvent.ACTION_UP, events.get(1).getAction());
        events.clear();
        assertFalse(input.deleteSurroundingText(1000000, 0));
        assertTrue(events.isEmpty());
    }
    @Test public void hideCancelsPendingShowAndStaleInputConnections() {
        view.showKeyboard(); InputConnection old = view.onCreateInputConnection(new EditorInfo());
        view.hideKeyboard(); activity.windowFocusChanged(true);
        ShadowLooper.idleMainLooper(500, TimeUnit.MILLISECONDS);
        InputMethodManager ime = (InputMethodManager) activity.get().getSystemService(Context.INPUT_METHOD_SERVICE);
        assertFalse(Shadows.shadowOf(ime).isSoftInputVisible());
        old.commitText("не отправлять", 1);
        assertTrue(events.isEmpty());
        view.showKeyboard();
        old.sendKeyEvent(new KeyEvent(KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_A));
        assertTrue(events.isEmpty());
        view.onCreateInputConnection(new EditorInfo()).sendKeyEvent(new KeyEvent(KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_B));
        assertEquals(1, events.size());
        activity.get().setContentView(new android.view.View(activity.get()));
        assertFalse(view.onCheckIsTextEditor());
    }
}
