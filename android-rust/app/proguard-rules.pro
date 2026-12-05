# Rust resolves these JVM names and signatures directly.
-keep class io.beam.android.rust.BeamNative { *; }
-keep class io.beam.android.rust.BeamNativeException { *; }
-keep interface io.beam.android.rust.HostCallback { *; }
-keep interface io.beam.android.rust.PacketCallback { *; }
-keepclassmembers class * implements io.beam.android.rust.HostCallback {
    void onHost(java.lang.String, byte[]);
}
-keepclassmembers class * implements io.beam.android.rust.PacketCallback {
    boolean onPacket(int, java.nio.ByteBuffer, int, long, boolean);
    void onVideoFormat(int, int, int, int);
    void onAudioFormat(int, int, int);
    void onState(java.lang.String, java.lang.String);
}
