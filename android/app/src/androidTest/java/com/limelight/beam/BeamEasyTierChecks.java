package com.limelight.beam;

import android.content.Context;
import android.util.Base64;
import org.json.JSONObject;
import java.nio.charset.StandardCharsets;

/** Device-side checks run on phone/API21/TV. No real VPN, account or adapter is started. */
final class BeamEasyTierChecks {
    private static String invitation(JSONObject json) {
        return "beam-easytier:v1:" + Base64.encodeToString(json.toString().getBytes(StandardCharsets.UTF_8), Base64.URL_SAFE | Base64.NO_WRAP | Base64.NO_PADDING);
    }
    private static JSONObject fixture() throws Exception {
        return new JSONObject().put("version", 1).put("network", "beam-" + new String(new char[32]).replace('\0', 'a'))
                .put("secret", new String(new char[64]).replace('\0', 'b')).put("subnet", "10.213.91.0")
                .put("peers", "tcp://node.example:11010 udp://[2001:db8::1]:11010").put("port", 49000).put("direct_only", false);
    }
    private static void reject(JSONObject json) throws Exception {
        try { new BeamEasyTierProfile(invitation(json)); } catch (Exception expected) { return; }
        throw new AssertionError("Invalid network invitation accepted");
    }
    static void run(Context context) throws Exception {
        BeamEasyTierProfile profile = new BeamEasyTierProfile(invitation(fixture()));
        if (!"10.213.91.1:49000".equals(profile.serverAddress())) throw new AssertionError("Server endpoint");
        if (!profile.validClientIp("10.213.91.2") || profile.validClientIp("10.213.91.1") || profile.validClientIp("10.213.91.256") || profile.validClientIp("10.214.91.3")) throw new AssertionError("DHCP address policy");
        String config = profile.toml();
        if (!config.contains("enable_encryption = true") || !config.contains("bind_device = false") ||
                !config.contains("enable_exit_node = false") || !config.contains("relay_network_whitelist = \"\"")) throw new AssertionError("VPN policy");
        reject(fixture().put("port", 49000.5)); reject(fixture().put("port", 65515));
        reject(fixture().put("extra", true)); reject(fixture().put("version", 2));
        reject(fixture().put("subnet", "10.999.0.0")); reject(fixture().put("direct_only", "false"));
        reject(fixture().put("peers", "tcp://node:0")); reject(fixture().put("peers", "tcp://node:11010\nsecret=oops"));
        reject(fixture().put("network", "beam-evil\"")); reject(fixture().put("peers", ""));
        // Ensures the packaged JNI binary can be loaded and its exported methods
        // resolve on this API/ABI, including API 21. Keep native workers stopped.
        if (android.os.Build.VERSION.SDK_INT >= 24) {
            BeamEasyTierNative.stop();
            if (new JSONObject(BeamEasyTierNative.status(profile.serverIp())).optBoolean("running")) throw new AssertionError("Idle native tunnel");
        }
        context.getSharedPreferences(BeamEasyTierProfile.PREFERENCES, Context.MODE_PRIVATE).edit().clear().commit();
        if (BeamEasyTierService.active()) throw new AssertionError("Unexpected VPN start");
    }
}
