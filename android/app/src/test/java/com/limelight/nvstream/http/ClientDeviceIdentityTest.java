package com.limelight.nvstream.http;

import org.junit.Test;
import java.net.URLDecoder;
import java.nio.charset.StandardCharsets;
import static org.junit.Assert.*;

public class ClientDeviceIdentityTest {
    @Test public void reportsDeviceModel() {
        assertEquals("Beam Android - Google Pixel 10", ClientDeviceIdentity.name("Google", "Pixel 10"));
    }
    @Test public void avoidsDuplicatingVendor() {
        assertEquals("Beam Android - SONY TV", ClientDeviceIdentity.name("Sony", "SONY TV"));
    }
    @Test public void providesFallbackAndCleansControls() {
        assertEquals("Beam Android - Android device", ClientDeviceIdentity.name(null, "\n\t"));
        assertEquals("Beam Android - TV Box", ClientDeviceIdentity.name("", " TV\n Box "));
    }
    @Test public void queryCannotInjectParameters() throws Exception {
        String encoded = ClientDeviceIdentity.encodedName("Maker", "Box&updateState=0+ТВ");
        assertFalse(encoded.contains("&"));
        assertEquals(ClientDeviceIdentity.name("Maker", "Box&updateState=0+ТВ"), URLDecoder.decode(encoded, "UTF-8"));
    }
    @Test public void boundsUtf8WithoutSplittingSurrogates() {
        String value = ClientDeviceIdentity.name("ТВ", "😀".repeat(100));
        assertTrue(value.getBytes(StandardCharsets.UTF_8).length <= 128);
        assertFalse(Character.isHighSurrogate(value.charAt(value.length()-1)));
        assertFalse(value.contains("\ufffd"));
    }
}
