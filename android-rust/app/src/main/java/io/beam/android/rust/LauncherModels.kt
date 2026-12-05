package io.beam.android.rust

import android.content.SharedPreferences
import android.graphics.Bitmap
import java.util.Locale

internal enum class FormFactor(val columns: Int) {
    Phone(1), Tablet(2), TV(2);

    val twoPane: Boolean get() = this != Phone
}

internal fun formFactor(width: Int, height: Int, television: Boolean): FormFactor = when {
    television -> FormFactor.TV
    width >= 600 && height >= 480 -> FormFactor.Tablet
    else -> FormFactor.Phone
}

internal data class ProfileValues<T>(val full: T, val work: T) {
    operator fun get(profile: Profile): T = if (profile == Profile.FullCapture) full else work
    fun with(profile: Profile, value: T): ProfileValues<T> =
        if (profile == Profile.FullCapture) copy(full = value) else copy(work = value)
}

internal enum class CodecChoice(val title: String, val mask: Int) {
    Auto("Автоматически", 0), AVC("H.264", 1), HEVC("HEVC", 0x100), AV1("AV1", 0x1000),
}

internal data class DeviceOptions(
    val stretch: Boolean = false,
    val codec: CodecChoice = CodecChoice.Auto,
    val gamepad: Boolean = true,
    val trackpad: Boolean = false,
    val pip: Boolean = false,
    val beamButton: Boolean = true,
    val notifications: Boolean = true,
    val statistics: Boolean = false,
    val tvButton: Boolean = false,
    val buttonSize: Int = 56,
    val buttonOpacity: Int = 80,
    val buttonX: Float = .97f,
    val buttonY: Float = .18f,
)

internal data class Computer(val host: Host, val preview: Bitmap? = null)

internal fun matchingHosts(hosts: Collection<Host>, query: String): List<Host> {
    val term = query.trim()
    return hosts.filter {
        term.isEmpty() || it.name.contains(term, ignoreCase = true) || it.address.contains(term, ignoreCase = true)
    }.sortedWith(compareBy({ it.status }, { it.name.lowercase(Locale.ROOT) }, { it.id }))
}

internal data class Diagnostics(val name: String, val json: String)

internal data class Connection(
    val host: Host,
    val needsLogin: Boolean = host.status != HostStatus.Online,
    val busy: Boolean = false,
    val pin: String? = null,
    val displays: List<RemoteDisplay> = emptyList(),
    val error: String? = null,
)

internal data class LauncherState(
    val version: String = "",
    val profile: Profile = Profile.Work,
    val profiles: ProfileValues<StreamOptions> = ProfileValues(StreamOptions(), StreamOptions()),
    val device: ProfileValues<DeviceOptions> = ProfileValues(DeviceOptions(), DeviceOptions()),
    val hosts: Map<String, Computer> = emptyMap(),
    val connection: Connection? = null,
    val scanning: Boolean = true,
    val lan: Boolean = true,
    val error: String? = null,
    val notice: String? = null,
    val noticeId: Long = 0,
    val diagnosticFiles: List<String> = emptyList(),
    val diagnostic: Diagnostics? = null,
)

internal val resolutions = listOf(854 to 480, 1280 to 720, 1600 to 900, 1920 to 1080)
internal val frameRates = listOf(30, 60, 90, 120)
internal fun modeTitle(options: StreamOptions) = "${options.width} × ${options.height} · ${options.fps} FPS"


internal fun readDeviceOptions(prefs: SharedPreferences, profile: Profile): DeviceOptions {
    val prefix = profile.value + "."
    return DeviceOptions(
        stretch = prefs.getBoolean(prefix + "stretch", false),
        codec = CodecChoice.entries.firstOrNull { it.name == prefs.getString(prefix + "codec", null) } ?: CodecChoice.Auto,
        gamepad = prefs.getBoolean(prefix + "gamepad", true),
        trackpad = prefs.getBoolean(prefix + "trackpad", profile == Profile.Work),
        pip = prefs.getBoolean(prefix + "pip", false),
        beamButton = prefs.getBoolean(prefix + "beamButton", true),
        notifications = prefs.getBoolean(prefix + "notifications", true),
        statistics = prefs.getBoolean(prefix + "statistics", false),
        tvButton = prefs.getBoolean(prefix + "tvButton", false),
        buttonSize = prefs.getInt(prefix + "buttonSize", 56).coerceIn(48, 80),
        buttonOpacity = prefs.getInt(prefix + "buttonOpacity", 80).coerceIn(45, 100),
        buttonX = prefs.getFloat(prefix + "buttonX", .97f).takeIf { it.isFinite() }?.coerceIn(0f, 1f) ?: .97f,
        buttonY = prefs.getFloat(prefix + "buttonY", .18f).takeIf { it.isFinite() }?.coerceIn(0f, 1f) ?: .18f,
    )
}

internal fun writeDeviceOptions(prefs: SharedPreferences, profile: Profile, options: DeviceOptions) {
    val prefix = profile.value + "."
    prefs.edit().putBoolean(prefix + "stretch", options.stretch).putString(prefix + "codec", options.codec.name)
        .putBoolean(prefix + "gamepad", options.gamepad).putBoolean(prefix + "trackpad", options.trackpad)
        .putBoolean(prefix + "pip", options.pip).putBoolean(prefix + "beamButton", options.beamButton)
        .putBoolean(prefix + "notifications", options.notifications).putBoolean(prefix + "statistics", options.statistics)
        .putBoolean(prefix + "tvButton", options.tvButton).putInt(prefix + "buttonSize", options.buttonSize)
        .putInt(prefix + "buttonOpacity", options.buttonOpacity).putFloat(prefix + "buttonX", options.buttonX)
        .putFloat(prefix + "buttonY", options.buttonY).apply()
}
