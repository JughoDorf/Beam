// The native host links both services and network policy with one Rust runtime.
pub use beam_netcore;

mod accounts;
#[cfg(windows)]
mod adapters;
mod app_config;
#[cfg(any(windows, test))]
mod app_hdr;
mod app_hooks;
mod app_launch_config;
mod app_lifecycle;
mod app_list;
#[cfg(windows)]
mod audio_apps;
mod audio_cipher;
#[cfg(windows)]
mod audio_devices;
mod audio_encoder;
mod audio_packets;
mod audio_queue;
mod auto_tune;
mod avcodec_encoder;
#[cfg(any(windows, test))]
mod beam_connect_id;
mod nvenc_frame;
mod capture_frames;
mod capture_lifecycle;
mod capture_pool;
mod capture_registry;
mod capture_session;
mod capture_subscribers;
mod capture_target;
mod capture_worker;
mod config_text;
mod control_cipher;
mod control_dispatch;
mod control_sessions;
#[path = "../../wire/control_v2.rs"]
mod control_v2;
#[cfg(windows)]
mod d3d11_converter;
mod display_catalogue;
mod display_retry;
mod display_state;
mod drawing;
mod encode_loop;
#[cfg(windows)]
mod dxgi_capture;
mod encoder_probe;
mod fec;
mod gamepad_home;
mod http_chunks;
#[cfg(windows)]
mod http_listener;
mod http_request;
mod http_response;
mod http_routes;
mod input_queue;
mod launch;
mod login_attempts;
#[cfg(windows)]
mod mdns;
mod media_handshake;
#[cfg(windows)]
mod media_io;
mod media_queue;
#[cfg(windows)]
mod pacing;
mod pairing;
mod paired_certificates;
mod pending_pairings;
mod pending_launch;
#[cfg(windows)]
mod process_loopback;
#[cfg(windows)]
mod process_snapshot;
#[cfg(windows)]
mod qos;
#[cfg(windows)]
mod stream_tuning;
mod rtsp;
mod rtsp_rate;
mod rtsp_server;
mod rtsp_sessions;
#[cfg(any(test, all(windows, target_env = "gnu", feature = "server-entry")))]
mod runtime;
mod server_info;
mod session_start;
mod sessions;
#[cfg(windows)]
mod software_capture;
mod state_file;
mod tls_server;
#[cfg(windows)]
mod udp_send;
mod video_cipher;
mod video_packets;
#[cfg(windows)]
mod video_send;
#[cfg(any(windows, test))]
mod virtual_display;
#[cfg(windows)]
mod vigem_bus;
#[cfg(windows)]
mod wasapi_capture;
mod web_session;
#[cfg(windows)]
mod wgc_capture;
#[cfg(windows)]
mod wgc_target;
#[cfg(windows)]
mod win32_desktop;
#[cfg(windows)]
mod win32_environment;
#[cfg(any(windows, test))]
mod win32_gamepad;
#[cfg(windows)]
mod win32_input;
#[cfg(windows)]
mod win32_pointer;
#[cfg(windows)]
mod win32_process;
#[cfg(windows)]
mod win32_session;

use std::ffi::c_char;

#[unsafe(no_mangle)]
pub extern "C" fn beam_host_version() -> *const c_char {
    concat!(env!("CARGO_PKG_VERSION"), "\0").as_ptr().cast()
}
