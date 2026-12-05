#[cfg(feature = "transport")]
use std::{env, fs, path::PathBuf};

fn main() {
    #[cfg(feature = "windows-probe")]
    build_probe();
    #[cfg(feature = "android-transport")]
    if env::var("CARGO_CFG_TARGET_OS").as_deref() == Ok("android") {
        build_android();
    }
}

#[cfg(feature = "windows-probe")]
fn build_probe() {
    let target = env::var("TARGET").expect("Cargo target");
    assert_eq!(
        target, "x86_64-pc-windows-msvc",
        "video-probe requires Windows x64 MSVC"
    );
    let manifest = PathBuf::from(env::var_os("CARGO_MANIFEST_DIR").expect("Cargo manifest path"));
    let client = manifest.join("../../client");
    let transport = client.join("moonlight-common-c/moonlight-common-c");
    let windows = client.join("libs/windows");

    let mut build = cc::Build::new();
    build
        .file("src/native.c")
        .include(manifest.join("src"))
        .include(transport.join("src"))
        .include(transport.join("enet/include"))
        .include(transport.join("nanors"))
        .include(transport.join("nanors/deps"))
        .include(transport.join("nanors/deps/obl"))
        .include(windows.join("include"))
        .include(windows.join("include/x64"))
        .define("HAS_SOCKLEN_T", None)
        .define("BEAM_RUST_MEDIA_RECEIVE", None)
        .define("BEAM_RUST_LOW_LATENCY", None)
        .define("BEAM_RUST_CONTROL_FEEDBACK", None)
        .define("BEAM_RUST_CONTROL_RECOVERY", None)
        .define("BEAM_RUST_CONTROL_RECEIVE", None)
        .define("BEAM_RUST_CONTROL_SEND", None)
        .define("BEAM_RUST_CONTROL_TCP", None)
        .define("BEAM_RUST_RTSP_EXCHANGE", None)
        .define("BEAM_RUST_SDP", None)
        .define("BEAM_RUST_VIDEO_QUEUE", None)
        .define("BEAM_RUST_CONNECTION", None)
        .define("HAS_QOS_FLOWID", "1")
        .define("HAS_PQOS_FLOWID", "1")
        .define("NDEBUG", None)
        .define("WIN32_LEAN_AND_MEAN", None);
    for directory in ["src", "enet"] {
        let directory = transport.join(directory);
        println!("cargo:rerun-if-changed={}", directory.display());
        let mut files: Vec<_> = fs::read_dir(&directory)
            .expect("vendored Moonlight sources")
            .map(|entry| entry.expect("Moonlight source entry").path())
            .filter(|file| file.extension().is_some_and(|ext| ext == "c"))
            .filter(|file| {
                file.file_name().is_some_and(|name| {
                    name != "RtpAudioQueue.c"
                        && name != "RtpVideoQueue.c"
                        && name != "VideoDepacketizer.c"
                        && name != "SdpGenerator.c"
                        && name != "InputStream.c"
                        && name != "VideoStream.c"
                        && name != "AudioStream.c"
                })
            })
            .collect();
        files.sort();
        build.files(files);
    }
    println!("cargo:rerun-if-changed=src/native.c");
    println!("cargo:rerun-if-changed=src/input_abi.c");
    build.file("src/input_abi.c");
    println!("cargo:rerun-if-changed=src/audio_stream_adapter.c");
    build.file("src/audio_stream_adapter.c");
    println!("cargo:rerun-if-changed=src/video_queue_adapter.c");
    build.file("src/video_queue_adapter.c");
    println!("cargo:rerun-if-changed=src/media_receive.h");
    println!("cargo:rerun-if-changed=src/control_cipher.h");
    println!("cargo:rerun-if-changed=src/control_feedback.h");
    println!("cargo:rerun-if-changed=src/control_recovery.h");
    println!("cargo:rerun-if-changed=src/control_receive.h");
    println!("cargo:rerun-if-changed=src/control_send.h");
    println!("cargo:rerun-if-changed=src/control_tcp.h");
    println!("cargo:rerun-if-changed=src/rtsp_exchange.h");
    println!("cargo:rerun-if-changed=src/sdp.h");
    println!("cargo:rerun-if-changed=src/sdp_adapter.c");
    build.file("src/sdp_adapter.c");
    if cfg!(feature = "windows-viewer") {
        println!("cargo:rerun-if-changed=src/window.c");
        println!("cargo:rerun-if-changed=src/d3d11.h");
        build.file("src/window.c").define("BEAM_MEDIA_VIEWER", None);
        println!("cargo:rerun-if-changed=src/overlay.h");
        println!("cargo:rerun-if-changed=src/overlay.c");
        build.file("src/overlay.c");
    }
    build.compile("beam_media_native");
    if cfg!(feature = "windows-viewer") {
        println!("cargo:rerun-if-changed=src/overlay_d2d.cpp");
        cc::Build::new()
            .cpp(true)
            .std("c++17")
            .include(windows.join("include"))
            .include(windows.join("include/x64"))
            .file("src/overlay_d2d.cpp")
            .compile("beam_overlay_d2d");
        println!("cargo:rustc-link-lib=dylib=d2d1");
        println!("cargo:rustc-link-lib=dylib=dwrite");
    }

    println!(
        "cargo:rustc-link-search=native={}",
        windows.join("lib/x64").display()
    );
    for library in ["avcodec", "avutil", "libcrypto", "ws2_32", "winmm"] {
        println!("cargo:rustc-link-lib=dylib={library}");
    }
    if cfg!(feature = "windows-viewer") {
        println!("cargo:rustc-link-lib=dylib=SDL3");
        println!("cargo:rustc-link-lib=dylib=opus");
        println!("cargo:rustc-link-lib=dylib=gdi32");
        println!("cargo:rustc-link-lib=dylib=user32");
    }
}

#[cfg(feature = "android-transport")]
fn build_android() {
    let manifest = PathBuf::from(env::var_os("CARGO_MANIFEST_DIR").expect("Cargo manifest path"));
    let transport = manifest.join("../../client/moonlight-common-c/moonlight-common-c");
    let openssl = env::var_os("DEP_OPENSSL_INCLUDE").expect("vendored Android OpenSSL headers");
    let mut build = cc::Build::new();
    build
        .std("gnu11")
        .include(manifest.join("src"))
        .include(&transport.join("src"))
        .include(&transport.join("enet/include"))
        .include(&transport.join("nanors"))
        .include(&transport.join("nanors/deps"))
        .include(&transport.join("nanors/deps/obl"))
        .include(openssl)
        .define("HAS_SOCKLEN_T", None)
        .define("HAS_CLOCK_GETTIME", None)
        .define("NDEBUG", None)
        .define("BEAM_RUST_MEDIA_RECEIVE", None)
        .define("BEAM_RUST_CONTROL_FEEDBACK", None)
        .define("BEAM_RUST_CONTROL_RECOVERY", None)
        .define("BEAM_RUST_CONTROL_RECEIVE", None)
        .define("BEAM_RUST_CONTROL_SEND", None)
        .define("BEAM_RUST_CONTROL_TCP", None)
        .define("BEAM_RUST_RTSP_EXCHANGE", None)
        .define("BEAM_RUST_SDP", None)
        .define("BEAM_RUST_VIDEO_QUEUE", None)
        .define("BEAM_RUST_CONNECTION", None);
    let replaced = ["RtpAudioQueue.c", "RtpVideoQueue.c", "VideoDepacketizer.c",
        "SdpGenerator.c", "InputStream.c", "VideoStream.c", "AudioStream.c"];
    for directory in ["src", "enet"] {
        let directory = transport.join(directory);
        println!("cargo:rerun-if-changed={}", directory.display());
        let mut files: Vec<_> = fs::read_dir(&directory).expect("vendored Moonlight transport")
            .map(|each| each.expect("transport source").path())
            .filter(|file| file.extension().is_some_and(|ext| ext == "c")
                && !file.file_name().and_then(|name| name.to_str()).is_some_and(|name| replaced.contains(&name)))
            .collect();
        files.sort();
        build.files(files);
    }
    for source in ["android_native.c", "input_abi.c", "audio_stream_adapter.c",
        "video_queue_adapter.c", "sdp_adapter.c"] {
        build.file(manifest.join("src").join(source));
    }
    println!("cargo:rerun-if-changed=src");
    build.compile("beam_media_android");
}
