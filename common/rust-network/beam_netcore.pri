# The Rust DLL keeps the application's EH continuation protection enabled.
!win32-msvc|!equals(QT_ARCH, x86_64): error("Beam Rust network requires Windows x64 MSVC")
CONFIG(release, debug|release) {
    BEAM_NETCORE_DIR = $$clean_path($$BEAM_RUST_NETWORK_TARGET_DIR/x86_64-pc-windows-msvc/release)
    BEAM_NETCORE_LIB = $$BEAM_NETCORE_DIR/beam_netcore.dll.lib
    !exists($$BEAM_NETCORE_LIB)|!exists($$BEAM_NETCORE_DIR/beam_netcore.dll): error("Missing Beam Rust DLL or import library in $$BEAM_NETCORE_DIR")
    DEFINES += BEAM_RUST_NETWORK
    INCLUDEPATH += $$PWD/include
    LIBS += $$quote($$BEAM_NETCORE_LIB)
    PRE_TARGETDEPS += $$quote($$BEAM_NETCORE_LIB)
}
