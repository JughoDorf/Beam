package com.limelight.beam;

import com.limelight.nvstream.http.ComputerDetails;
import org.junit.Test;
import java.io.File;
import java.io.FileInputStream;
import java.security.cert.CertificateFactory;
import java.security.cert.X509Certificate;
import java.security.cert.CertificateException;
import java.io.IOException;
import static org.junit.Assert.*;
import static org.junit.Assume.assumeTrue;

/** Native OpenSSL closes each response and rejects TLS session resumption. */
public final class BeamOpenSslTest {
    @Test public void repeatedRequestsToReleasedServerTlsConfiguration() throws Exception {
        String certificate = System.getProperty("beam.tls.cert", System.getenv("BEAM_TLS_CERT"));
        assumeTrue("Run tests/openssl_fixture.cpp for the native OpenSSL regression", certificate != null);
        run(certificate, System.getProperty("beam.tls.host", "127.0.0.1"));
    }

    public static void run(String certificate, String host) throws Exception {
        ComputerDetails pc = new ComputerDetails();
        pc.activeAddress = new ComputerDetails.AddressTuple(host, 47400);
        pc.httpsPort = 47400;
        try (FileInputStream input = new FileInputStream(new File(certificate))) {
            pc.serverCert = (X509Certificate) CertificateFactory.getInstance("X.509").generateCertificate(input);
        }
        BeamApi api = new BeamApi(pc, new BeamApiTest.Identity());
        try {
            // Login, PIN completion, card refresh and screen listing all use the
            // same BeamApi object. The second socket must not resume the first.
            for (int i = 0; i < 8; i++) {
                assertEquals("TLS regression", BeamApi.tag(api.serverInfo(), "BeamUser"));
            }
        } finally {
            api.close();
        }
        pc.serverCert = new BeamApiTest.Identity().cert;
        BeamApi changedCertificate = new BeamApi(pc, new BeamApiTest.Identity());
        try {
            changedCertificate.serverInfo();
            fail("A changed pinned server certificate must be rejected");
        } catch (IOException expected) {
            Throwable cause = expected;
            while (cause != null && !(cause instanceof CertificateException)) cause = cause.getCause();
            assertNotNull("Failure must come from certificate validation", cause);
        } finally {
            changedCertificate.close();
        }
    }
}
