package com.limelight.beam;

import com.limelight.R;
import java.io.IOException;
import java.net.ConnectException;
import java.net.SocketTimeoutException;
import java.security.cert.CertificateException;
import javax.net.ssl.SSLHandshakeException;
import org.junit.Test;
import static org.junit.Assert.*;

public final class BeamStabilityTest {
    @Test public void staleCompletionsCannotCommitAfterBackgroundOrNewTask() {
        BeamTaskGate gate = new BeamTaskGate(); gate.open(); int first = gate.next();
        assertTrue(gate.accepts(first)); int second = gate.next();
        assertFalse(gate.accepts(first)); assertTrue(gate.accepts(second));
        gate.close(); assertFalse(gate.accepts(second));
        gate.open(); assertFalse(gate.accepts(second)); assertTrue(gate.accepts(gate.next()));
    }
    @Test public void certificateMismatchIsExplainedEvenInsideTlsError() {
        SSLHandshakeException tls = new SSLHandshakeException("secret endpoint / token"); tls.initCause(new CertificateException());
        assertEquals(R.string.beam_error_certificate, BeamErrors.message(new IOException(tls)));
        assertEquals("IOException", BeamErrors.code(new IOException("password=private")));
        assertEquals(R.string.beam_error_tls, BeamErrors.message(new SSLHandshakeException("pointer")));
    }
    @Test public void authPermissionsAndNetworkFailuresHaveDifferentActions() {
        assertEquals(R.string.beam_error_credentials, BeamErrors.message(new BeamErrors.Credentials()));
        assertEquals(R.string.beam_error_sign_in, BeamErrors.message(new BeamErrors.Status(401)));
        assertEquals(R.string.beam_error_permission, BeamErrors.message(new BeamErrors.Status(403)));
        assertEquals(R.string.beam_error_timeout, BeamErrors.message(new IOException(new SocketTimeoutException())));
        assertEquals(R.string.beam_error_network, BeamErrors.message(new ConnectException()));
        assertEquals(R.string.beam_request_failed, BeamErrors.message(new IOException("untrusted server text")));
    }
    @Test public void overlayClampsAfterRotationCutoutsAndWindowResize() {
        assertEquals(24f, BeamOverlayGeometry.clamp(-200, 720, 96, 24, 24), 0);
        assertEquals(600f, BeamOverlayGeometry.clamp(9999, 720, 96, 24, 24), 0);
        assertEquals(96f, BeamOverlayGeometry.clamp(0, 720, 96, 96, 24), 0);
        assertEquals(0f, BeamOverlayGeometry.clamp(24, 0, 96, 24, 24), 0);
        assertEquals(24f, BeamOverlayGeometry.clamp(Float.NaN, 720, 96, 24, 24), 0);
    }
}
