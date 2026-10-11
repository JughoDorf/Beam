package com.limelight.beam;

import android.content.Context;
import java.io.ByteArrayOutputStream;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.List;
import javax.net.ssl.HttpsURLConnection;

/**
 * Common EasyTier nodes for a Beam ID connection: the same HTTPS catalog the Beam host
 * reads, the last valid copy when it is unreachable, otherwise the built-in nodes.
 * Run on a worker thread: the download waits up to a few seconds.
 */
final class BeamNodeCatalog {
    private static final String URL_TEXT = "https://jughodorf.github.io/beam-site/easytier-nodes.txt";
    private static final String CACHE = "node_catalog";
    private BeamNodeCatalog() {}

    static List<String> candidates(Context context) {
        android.content.SharedPreferences prefs = context.getSharedPreferences(BeamEasyTierProfile.PREFERENCES, Context.MODE_PRIVATE);
        try {
            String catalog = download();
            List<String> result = BeamId.candidates(catalog);
            prefs.edit().putString(CACHE, catalog).apply();
            return result;
        } catch (Exception offline) {
            try { return BeamId.candidates(prefs.getString(CACHE, null)); }
            catch (Exception invalid) { return BeamId.candidates(null); }
        }
    }

    private static String download() throws Exception {
        HttpsURLConnection connection = (HttpsURLConnection) new URL(URL_TEXT).openConnection();
        try {
            // Ordinary certificate checks; a redirect could point the catalog elsewhere.
            connection.setInstanceFollowRedirects(false);
            connection.setConnectTimeout(3000); connection.setReadTimeout(3000);
            connection.setUseCaches(false);
            if (connection.getResponseCode() != HttpURLConnection.HTTP_OK) throw new java.io.IOException("Catalog unavailable");
            ByteArrayOutputStream body = new ByteArrayOutputStream();
            try (InputStream input = connection.getInputStream()) {
                byte[] buffer = new byte[4096];
                for (int count; (count = input.read(buffer)) > 0; ) {
                    body.write(buffer, 0, count);
                    if (body.size() > BeamId.CATALOG_BYTES) throw new java.io.IOException("Catalog too large");
                }
            }
            String text = new String(body.toByteArray(), StandardCharsets.UTF_8);
            BeamId.catalog(text);
            return text;
        } finally { connection.disconnect(); }
    }
}
