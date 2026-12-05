package io.beam.android.rust

import java.io.File
import org.json.JSONArray
import org.json.JSONObject

internal class BeamNativeException(payload: String) : RuntimeException(payload) {
    private val error = runCatching { JSONObject(payload) }.getOrNull()
    val code: String get() = error?.optString("code") ?: "native_error"
    val operation: String get() = error?.optString("operation") ?: ""
    override val message: String get() = error?.optString("message") ?: super.message.orEmpty()
}

internal fun interface HostCallback {
    fun onHost(json: String, jpeg: ByteArray?)
}

internal interface PacketCallback {
    // The Rust view is valid only for the duration of this call.
    fun onPacket(track: Int, bytes: java.nio.ByteBuffer, size: Int, ptsUs: Long, keyFrame: Boolean): Boolean
    fun onVideoFormat(codec: Int, width: Int, height: Int, fps: Int)
    fun onAudioFormat(rate: Int, channels: Int, samplesPerPacket: Int)
    fun onState(state: String, detail: String)
}

internal object BeamNative {
    init { System.loadLibrary("beam_android_ffi") }

    external fun open(path: String): Long
    external fun close(handle: Long)
    external fun version(): String
    external fun profiles(handle: Long): String
    external fun setProfile(handle: Long, full: Boolean)
    external fun saveProfile(handle: Long, full: Boolean, json: String)
    external fun hosts(handle: Long): String
    external fun refresh(handle: Long, browse: Boolean, previews: Boolean, callback: HostCallback)
    external fun addHost(handle: Long, address: String): String
    external fun signOut(handle: Long, hostId: String): String
    external fun removeHost(handle: Long, hostId: String)
    external fun newPin(): String
    external fun pairPassword(handle: Long, address: String, user: String, password: String): String
    external fun pairPin(handle: Long, address: String, pin: String): String
    external fun displays(handle: Long, hostId: String): String
    external fun wake(handle: Long, hostId: String)
    external fun startSession(handle: Long, hostId: String, displayId: Int, formats: Int, viewOnly: Boolean, callback: PacketCallback)
    external fun sessionCommand(handle: Long, kind: String, value: String): String?
    external fun sessionStats(handle: Long): String?
    external fun sendText(handle: Long, text: String): Boolean
    external fun requestIdr(handle: Long)
    external fun videoMetrics(handle: Long, decoder: String, hardware: Boolean, width: Int, height: Int, count: Long, decodeUs: Long)
    external fun input(handle: Long, kind: Int, a: Int, b: Int, c: Int): Boolean
    external fun gamepad(handle: Long, buttons: Int, lx: Int, ly: Int, rx: Int, ry: Int, lt: Int, rt: Int, kind: Int): Boolean
    external fun stopSession(handle: Long)
}

internal enum class Profile(val value: String, val title: String) {
    FullCapture("full_capture", "Полный захват"), Work("work", "Рабочий");

    companion object {
        fun active(json: String): Profile =
            if (JSONObject(json).getString("active") == FullCapture.value) FullCapture else Work
    }
}

internal enum class HostStatus { Online, NeedsSignIn, Offline }

internal data class Host(
    val id: String,
    val name: String,
    val address: String,
    val status: HostStatus,
    val pingMs: Long?,
    val canWake: Boolean = false,
    val paired: Boolean = false,
) {
    companion object {
        fun decode(json: JSONObject): Host = Host(
            id = json.getString("id"),
            name = json.getString("name"),
            address = json.getString("address"),
            status = when (json.getString("status")) {
                "online" -> HostStatus.Online
                "needs_sign_in" -> HostStatus.NeedsSignIn
                else -> HostStatus.Offline
            },
            pingMs = if (json.isNull("ping_ms")) null else json.getLong("ping_ms"),
            canWake = json.optBoolean("can_wake"),
            paired = json.optBoolean("paired"),
        )
    }
}

internal class BeamClient(directory: File) : AutoCloseable {
    val handle = BeamNative.open(directory.absolutePath)
    val version: String get() = BeamNative.version()
    val activeProfile: Profile get() = Profile.active(BeamNative.profiles(handle))
    fun setProfile(profile: Profile) = BeamNative.setProfile(handle, profile == Profile.FullCapture)
    fun hosts(): List<Host> = JSONArray(BeamNative.hosts(handle)).let { rows ->
        List(rows.length()) { index -> Host.decode(rows.getJSONObject(index)) }
    }

    fun refresh(browse: Boolean, previews: Boolean, onHost: (Host, ByteArray?) -> Unit) {
        BeamNative.refresh(handle, browse, previews) { json, jpeg -> onHost(Host.decode(JSONObject(json)), jpeg) }
    }

    fun pairPassword(address: String, user: String, password: String): Host =
        Host.decode(JSONObject(BeamNative.pairPassword(handle, address, user, password)))

    fun add(address: String) = Host.decode(JSONObject(BeamNative.addHost(handle, address)))
    fun signOut(id: String) = Host.decode(JSONObject(BeamNative.signOut(handle, id)))
    fun remove(id: String) = BeamNative.removeHost(handle, id)
    fun wake(id: String) = BeamNative.wake(handle, id)
    fun newPin(): String = BeamNative.newPin()

    fun pairPin(address: String, pin: String): Host =
        Host.decode(JSONObject(BeamNative.pairPin(handle, address, pin)))

    fun displays(host: Host): List<RemoteDisplay> = JSONArray(BeamNative.displays(handle, host.id)).let { rows ->
        List(rows.length()) { index -> decodeDisplay(rows.getJSONObject(index), index) }
    }

    fun profileOptions(): ProfileValues<StreamOptions> {
        val json = JSONObject(BeamNative.profiles(handle))
        fun load(profile: Profile) = json.getJSONObject(profile.value).let {
            StreamOptions(it.getInt("width"), it.getInt("height"), it.getInt("fps"), it.getBoolean("audio"),
                it.getBoolean("view_only"), it.getInt("bitrate_kbps"), it.getBoolean("adaptive_network"),
                it.getBoolean("clipboard"))
        }
        return ProfileValues(load(Profile.FullCapture), load(Profile.Work))
    }

    fun save(profile: Profile, options: StreamOptions) = BeamNative.saveProfile(handle, profile == Profile.FullCapture,
        JSONObject().put("width", options.width).put("height", options.height).put("fps", options.fps)
            .put("audio", options.audio).put("view_only", options.viewOnly).put("bitrate_kbps", options.bitrate)
            .put("adaptive_network", options.adaptive).put("clipboard", options.clipboard).toString())

    override fun close() = BeamNative.close(handle)
}

internal data class RemoteDisplay(
    val id: Int, val title: String, val width: Int, val height: Int, val refresh: Int, val virtual: Boolean,
    val number: Int, val x: Int, val y: Int, val primary: Boolean,
)
internal data class StreamOptions(
    val width: Int = 1280, val height: Int = 720, val fps: Int = 60,
    val audio: Boolean = false, val viewOnly: Boolean = true, val bitrate: Int = 10_000,
    val adaptive: Boolean = true, val clipboard: Boolean = false,
)

internal fun decodeDisplay(display: JSONObject, index: Int) = RemoteDisplay(
    display.getInt("id"), display.getString("title"), display.optInt("width"), display.optInt("height"),
    display.optInt("refresh"), display.optBoolean("virtual"), display.optInt("number", index + 1),
    display.optInt("x"), display.optInt("y"), display.optBoolean("primary"),
)
