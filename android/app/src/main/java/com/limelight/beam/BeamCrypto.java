package com.limelight.beam;

import org.bouncycastle.crypto.digests.SHA256Digest;
import org.bouncycastle.crypto.generators.PKCS5S2ParametersGenerator;
import org.bouncycastle.crypto.params.KeyParameter;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.CharBuffer;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.SecureRandom;
import java.util.Arrays;
import javax.crypto.Cipher;
import javax.crypto.spec.SecretKeySpec;

/** Password bytes stay on the device; only the authenticated pairing proof is sent. */
public final class BeamCrypto {
    private BeamCrypto() {}

    public static byte[] passwordKey(char[] password, byte[] salt, int iterations) throws IOException {
        if (salt.length < 16 || salt.length > 64 || iterations < 1000 || iterations > 1000000) {
            throw new IOException("Некорректные параметры входа Beam");
        }
        ByteBuffer encoded = StandardCharsets.UTF_8.encode(CharBuffer.wrap(password));
        byte[] utf8 = new byte[encoded.remaining()];
        encoded.get(utf8);
        try {
            PKCS5S2ParametersGenerator generator = new PKCS5S2ParametersGenerator(new SHA256Digest());
            generator.init(utf8, salt, iterations);
            return ((KeyParameter) generator.generateDerivedParameters(256)).getKey();
        } finally {
            Arrays.fill(utf8, (byte) 0);
            if (encoded.hasArray()) Arrays.fill(encoded.array(), (byte) 0);
        }
    }

    public static byte[] random(int length) {
        byte[] value = new byte[length];
        new SecureRandom().nextBytes(value);
        return value;
    }

    public static String hex(byte[] bytes) {
        char[] result = new char[bytes.length * 2];
        char[] digits = "0123456789abcdef".toCharArray();
        for (int i = 0; i < bytes.length; i++) {
            result[2 * i] = digits[(bytes[i] & 255) >>> 4];
            result[2 * i + 1] = digits[bytes[i] & 15];
        }
        return new String(result);
    }

    public static byte[] unhex(String text) throws IOException {
        if (text == null || text.length() % 2 != 0 || text.length() > 32768) throw new IOException("Некорректный ответ Beam");
        byte[] result = new byte[text.length() / 2];
        for (int i = 0; i < result.length; i++) {
            int a = Character.digit(text.charAt(2 * i), 16), b = Character.digit(text.charAt(2 * i + 1), 16);
            if (a < 0 || b < 0) throw new IOException("Некорректный ответ Beam");
            result[i] = (byte) (a * 16 + b);
        }
        return result;
    }

    public static byte[] concat(byte[]... parts) {
        int length = 0;
        for (byte[] part : parts) length += part.length;
        byte[] result = new byte[length];
        int offset = 0;
        for (byte[] part : parts) { System.arraycopy(part, 0, result, offset, part.length); offset += part.length; }
        return result;
    }

    public static byte[] hash(byte[] value) throws Exception {
        return MessageDigest.getInstance("SHA-256").digest(value);
    }

    public static byte[] aes(byte[] value, byte[] key, boolean encrypt) throws Exception {
        if (value.length == 0 || value.length % 16 != 0) throw new IOException("Некорректный ответ Beam");
        Cipher cipher = Cipher.getInstance("AES/ECB/NoPadding");
        cipher.init(encrypt ? Cipher.ENCRYPT_MODE : Cipher.DECRYPT_MODE, new SecretKeySpec(key, "AES"));
        return cipher.doFinal(value);
    }
}
