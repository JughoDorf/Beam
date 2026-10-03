package com.limelight.nvstream.http;

import java.io.UnsupportedEncodingException;
import java.net.URLEncoder;
import java.util.Locale;

/** Device-provided model label for PIN pairing, independent of the certificate identity. */
public final class ClientDeviceIdentity {
    private ClientDeviceIdentity() {}

    public static String name(String manufacturer, String model) {
        String vendor = clean(manufacturer);
        String hardware = clean(model);
        if (!vendor.isEmpty() && !hardware.toLowerCase(Locale.ROOT).startsWith(vendor.toLowerCase(Locale.ROOT))) {
            hardware = (vendor + " " + hardware).trim();
        }
        String label = "Beam Android - " + (hardware.isEmpty() ? "Android device" : hardware);
        StringBuilder bounded = new StringBuilder();
        int bytes = 0;
        for (int offset = 0; offset < label.length();) {
            int point = label.codePointAt(offset);
            int length = point <= 0x7f ? 1 : point <= 0x7ff ? 2 : point <= 0xffff ? 3 : 4;
            if (bytes + length > 128) break;
            bounded.appendCodePoint(point);
            bytes += length;
            offset += Character.charCount(point);
        }
        return bounded.toString().trim();
    }

    public static String encodedName(String manufacturer, String model) throws UnsupportedEncodingException {
        return URLEncoder.encode(name(manufacturer, model), "UTF-8");
    }

    private static String clean(String value) {
        if (value == null) return "";
        StringBuilder out = new StringBuilder();
        for (int offset = 0; offset < value.length();) {
            int point = value.codePointAt(offset);
            if (!Character.isISOControl(point)) out.appendCodePoint(point);
            offset += Character.charCount(point);
        }
        return out.toString().replaceAll("\\s+", " ").trim();
    }
}
