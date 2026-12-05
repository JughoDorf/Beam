use std::{
    collections::HashMap,
    io::{self, ErrorKind},
    panic::{AssertUnwindSafe, catch_unwind},
    path::PathBuf,
    ptr,
    sync::{
        Arc, LazyLock, Mutex,
        atomic::{AtomicI64, Ordering},
    },
};

use beam_client_core::profiles::{Mode, StreamOptions};
use beam_protocol::Result;
use jni::{
    JNIEnv,
    objects::{JObject, JString, JValue},
    sys::{jboolean, jlong, jstring},
};
use serde::Serialize;
use zeroize::Zeroizing;

use crate::client::{Client, HostStatus};

static NEXT_ID: AtomicI64 = AtomicI64::new(1);
static CLIENTS: LazyLock<Mutex<HashMap<jlong, Arc<Client>>>> =
    LazyLock::new(|| Mutex::new(HashMap::new()));
const EXCEPTION: &str = "io/beam/android/rust/BeamNativeException";

#[derive(Serialize)]
struct Failure<'a> {
    code: &'a str,
    operation: &'a str,
    message: &'a str,
}

fn boundary<T: Copy>(
    mut env: JNIEnv<'_>,
    id: Option<jlong>,
    operation: &str,
    failure: T,
    run: impl FnOnce(&mut JNIEnv<'_>) -> Result<T>,
) -> T {
    let (code, message) = match guarded(|| run(&mut env)) {
        Ok(value) => return value,
        Err(failure) => failure,
    };
    let _ = catch_unwind(AssertUnwindSafe(|| {
        if let Some(client) = id.and_then(|id| lookup(id).ok()) {
            client.failure(operation, code);
        }
        if !env.exception_check().unwrap_or(true) {
            let error = Failure {
                code,
                operation,
                message: &message,
            };
            let json = serde_json::to_string(&error).unwrap_or_else(|_| message.clone());
            let _ = env.throw_new(EXCEPTION, json);
        }
    }));
    failure
}

fn guarded<T>(run: impl FnOnce() -> Result<T>) -> std::result::Result<T, (&'static str, String)> {
    let result = catch_unwind(AssertUnwindSafe(run));
    match result {
        Ok(Ok(value)) => Ok(value),
        Ok(Err(error)) => {
            let code = match error.downcast_ref::<io::Error>().map(io::Error::kind) {
                Some(ErrorKind::InvalidInput) => "invalid_input",
                Some(ErrorKind::PermissionDenied) => "authorization",
                Some(ErrorKind::Unsupported) => "unsupported",
                Some(ErrorKind::NotFound) => "not_found",
                Some(ErrorKind::AlreadyExists) => "busy",
                _ => "native_error",
            };
            Err((code, error.to_string()))
        }
        Err(_) => Err(("rust_panic", "Beam native operation failed".to_owned())),
    }
}

fn locked() -> Result<std::sync::MutexGuard<'static, HashMap<jlong, Arc<Client>>>> {
    CLIENTS
        .lock()
        .map_err(|_| io::Error::other("Native handles unavailable").into())
}

fn lookup(id: jlong) -> Result<Arc<Client>> {
    locked()?.get(&id).cloned().ok_or_else(|| {
        io::Error::new(ErrorKind::NotFound, "Beam native client has been closed").into()
    })
}

fn read(env: &mut JNIEnv<'_>, value: &JString<'_>) -> Result<String> {
    Ok(env.get_string(value)?.into())
}

fn string(env: &mut JNIEnv<'_>, text: &str) -> Result<jstring> {
    Ok(env.new_string(text)?.into_raw())
}

fn json(env: &mut JNIEnv<'_>, value: &impl Serialize) -> Result<jstring> {
    string(env, &serde_json::to_string(value)?)
}

fn runtime() -> io::Result<tokio::runtime::Runtime> {
    tokio::runtime::Builder::new_current_thread()
        .enable_all()
        .build()
}

#[unsafe(no_mangle)]
extern "system" fn Java_io_beam_android_rust_BeamNative_open(
    env: JNIEnv<'_>,
    _: JObject<'_>,
    path: JString<'_>,
) -> jlong {
    boundary(env, None, "open", 0, |env| {
        let client = Arc::new(Client::open(PathBuf::from(read(env, &path)?))?);
        let id = NEXT_ID.fetch_add(1, Ordering::Relaxed);
        locked()?.insert(id, client);
        Ok(id)
    })
}

#[unsafe(no_mangle)]
extern "system" fn Java_io_beam_android_rust_BeamNative_close(
    env: JNIEnv<'_>,
    _: JObject<'_>,
    id: jlong,
) {
    boundary(env, Some(id), "close", (), |_: &mut JNIEnv<'_>| {
        let client = locked()?.remove(&id);
        if let Some(client) = client {
            client.close()?
        }
        Ok(())
    });
}

#[unsafe(no_mangle)]
extern "system" fn Java_io_beam_android_rust_BeamNative_version(
    env: JNIEnv<'_>,
    _: JObject<'_>,
) -> jstring {
    boundary(env, None, "version", ptr::null_mut(), |env| {
        string(env, env!("CARGO_PKG_VERSION"))
    })
}

#[unsafe(no_mangle)]
extern "system" fn Java_io_beam_android_rust_BeamNative_profiles(
    env: JNIEnv<'_>,
    _: JObject<'_>,
    id: jlong,
) -> jstring {
    boundary(env, Some(id), "profiles", ptr::null_mut(), |env| {
        json(env, &lookup(id)?.profiles()?)
    })
}

#[unsafe(no_mangle)]
extern "system" fn Java_io_beam_android_rust_BeamNative_setProfile(
    env: JNIEnv<'_>,
    _: JObject<'_>,
    id: jlong,
    full: jboolean,
) {
    boundary(env, Some(id), "set_profile", (), |_| {
        lookup(id)?.set_profile(Mode::from_full_capture(full != 0))
    });
}

#[unsafe(no_mangle)]
extern "system" fn Java_io_beam_android_rust_BeamNative_saveProfile(
    env: JNIEnv<'_>,
    _: JObject<'_>,
    id: jlong,
    full: jboolean,
    value: JString<'_>,
) {
    boundary(env, Some(id), "save_profile", (), |env| {
        let options: StreamOptions = serde_json::from_str(&read(env, &value)?)?;
        lookup(id)?.save_profile(Mode::from_full_capture(full != 0), options)
    });
}

#[unsafe(no_mangle)]
extern "system" fn Java_io_beam_android_rust_BeamNative_hosts(
    env: JNIEnv<'_>,
    _: JObject<'_>,
    id: jlong,
) -> jstring {
    boundary(env, Some(id), "hosts", ptr::null_mut(), |env| {
        json(env, &lookup(id)?.snapshot()?)
    })
}

fn notify(
    env: &mut JNIEnv<'_>,
    callback: &JObject<'_>,
    status: &HostStatus,
    jpeg: Option<&[u8]>,
) -> Result<()> {
    env.with_local_frame(4, |env| -> Result<()> {
        let info = env.new_string(serde_json::to_string(status)?)?;
        let image: JObject<'_> = match jpeg {
            Some(data) => env.byte_array_from_slice(data)?.into(),
            None => JObject::null(),
        };
        env.call_method(
            callback,
            "onHost",
            "(Ljava/lang/String;[B)V",
            &[JValue::Object(info.as_ref()), JValue::Object(&image)],
        )?;
        Ok(())
    })
}

#[unsafe(no_mangle)]
extern "system" fn Java_io_beam_android_rust_BeamNative_refresh(
    env: JNIEnv<'_>,
    _: JObject<'_>,
    id: jlong,
    browse: jboolean,
    previews: jboolean,
    callback: JObject<'_>,
) {
    boundary(env, Some(id), "refresh", (), |env| {
        let client = lookup(id)?;
        let mut reported = Ok(());
        runtime()?.block_on(client.refresh(browse != 0, previews != 0, |status, jpeg| {
            if reported.is_ok() {
                reported = notify(env, &callback, status, jpeg);
            }
        }))?;
        reported
    });
}

#[unsafe(no_mangle)]
extern "system" fn Java_io_beam_android_rust_BeamNative_addHost(
    env: JNIEnv<'_>,
    _: JObject<'_>,
    id: jlong,
    address: JString<'_>,
) -> jstring {
    boundary(env, Some(id), "add_host", ptr::null_mut(), |env| {
        let host = runtime()?.block_on(lookup(id)?.add_host(&read(env, &address)?))?;
        json(env, &host)
    })
}

#[unsafe(no_mangle)]
extern "system" fn Java_io_beam_android_rust_BeamNative_signOut(
    env: JNIEnv<'_>,
    _: JObject<'_>,
    id: jlong,
    host: JString<'_>,
) -> jstring {
    boundary(env, Some(id), "sign_out", ptr::null_mut(), |env| {
        let host = read(env, &host)?;
        json(env, &lookup(id)?.sign_out(&host)?)
    })
}

#[unsafe(no_mangle)]
extern "system" fn Java_io_beam_android_rust_BeamNative_removeHost(
    env: JNIEnv<'_>,
    _: JObject<'_>,
    id: jlong,
    host: JString<'_>,
) {
    boundary(env, Some(id), "remove_host", (), |env| {
        lookup(id)?.remove(&read(env, &host)?)
    });
}

#[unsafe(no_mangle)]
extern "system" fn Java_io_beam_android_rust_BeamNative_newPin(
    env: JNIEnv<'_>,
    _: JObject<'_>,
) -> jstring {
    boundary(env, None, "new_pin", ptr::null_mut(), |env| {
        string(env, &Client::new_pin()?)
    })
}

#[unsafe(no_mangle)]
extern "system" fn Java_io_beam_android_rust_BeamNative_pairPassword(
    env: JNIEnv<'_>,
    _: JObject<'_>,
    id: jlong,
    address: JString<'_>,
    user: JString<'_>,
    password: JString<'_>,
) -> jstring {
    boundary(env, Some(id), "pair_password", ptr::null_mut(), |env| {
        let address = read(env, &address)?;
        let user = read(env, &user)?;
        let password = Zeroizing::new(read(env, &password)?);
        let status = runtime()?.block_on(lookup(id)?.pair_password(&address, &user, &password))?;
        json(env, &status)
    })
}

#[unsafe(no_mangle)]
extern "system" fn Java_io_beam_android_rust_BeamNative_pairPin(
    env: JNIEnv<'_>,
    _: JObject<'_>,
    id: jlong,
    address: JString<'_>,
    pin: JString<'_>,
) -> jstring {
    boundary(env, Some(id), "pair_pin", ptr::null_mut(), |env| {
        let address = read(env, &address)?;
        let pin = Zeroizing::new(read(env, &pin)?);
        let status = runtime()?.block_on(lookup(id)?.pair_pin(&address, &pin))?;
        json(env, &status)
    })
}

#[unsafe(no_mangle)]
extern "system" fn Java_io_beam_android_rust_BeamNative_displays(
    env: JNIEnv<'_>,
    _: JObject<'_>,
    id: jlong,
    host: JString<'_>,
) -> jstring {
    boundary(env, Some(id), "displays", ptr::null_mut(), |env| {
        let host = read(env, &host)?;
        let displays = runtime()?.block_on(lookup(id)?.displays(&host))?;
        let result: Vec<_> = displays.iter().map(|app| {
            serde_json::json!({
                "id": app.id, "title": app.display_title(), "number": app.number,
                "width": app.width, "height": app.height, "refresh": app.refresh,
                "x": app.x, "y": app.y, "primary": app.primary == 1, "virtual": app.virtual_display == 1,
            })
        }).collect();
        json(env, &result)
    })
}

#[unsafe(no_mangle)]
extern "system" fn Java_io_beam_android_rust_BeamNative_wake(
    env: JNIEnv<'_>,
    _: JObject<'_>,
    id: jlong,
    host: JString<'_>,
) {
    boundary(env, Some(id), "wake", (), |env| {
        lookup(id)?.wake(&read(env, &host)?)
    });
}

#[unsafe(no_mangle)]
extern "system" fn Java_io_beam_android_rust_BeamNative_stopSession(
    env: JNIEnv<'_>,
    _: JObject<'_>,
    id: jlong,
) {
    boundary(env, Some(id), "stop_session", (), |_| {
        lookup(id)?.stop_session()
    });
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn panics_are_converted_to_jvm_safe_failures() {
        let (code, message) = guarded::<()>(|| panic!("sensitive content")).unwrap_err();
        assert_eq!(code, "rust_panic");
        assert!(!message.contains("sensitive content"));
    }

    #[test]
    fn invalid_native_calls_are_structured() {
        let failure =
            guarded::<()>(|| Err(io::Error::new(ErrorKind::InvalidInput, "bad profile").into()))
                .unwrap_err();
        assert_eq!(failure.0, "invalid_input");
        assert_eq!(failure.1, "bad profile");
        assert!(lookup(i64::MAX).is_err());
    }
}

#[cfg(target_os = "android")]
mod media {
    use super::*;
    use crate::transport::{DisplayMetrics, Listener};
    use beam_client_core::session::{EncodedPacket, PacketSink, Track};
    use beam_media::{VideoCodec, android};
    use jni::{JavaVM, objects::GlobalRef, sys::jint};
    use std::sync::Mutex;

    struct KotlinPackets {
        vm: JavaVM,
        callback: GlobalRef,
        views: [Mutex<Option<DirectView>>; 2],
    }

    struct DirectView {
        address: usize,
        capacity: usize,
        buffer: GlobalRef,
    }

    impl KotlinPackets {
        fn call<T>(
            &self,
            run: impl FnOnce(&mut JNIEnv<'_>) -> jni::errors::Result<T>,
        ) -> io::Result<T> {
            let mut env = self
                .vm
                .attach_current_thread_permanently()
                .map_err(io::Error::other)?;
            let result = env.with_local_frame(5, run);
            if matches!(result, Err(jni::errors::Error::JavaException)) {
                env.exception_clear().map_err(io::Error::other)?;
            }
            result.map_err(io::Error::other)
        }
    }

    impl PacketSink for KotlinPackets {
        fn submit(&self, packet: EncodedPacket<'_>) -> io::Result<()> {
            let track = usize::from(packet.track == Track::Audio);
            let mut cached = self.views[track]
                .lock()
                .map_err(|_| io::Error::other("Packet view unavailable"))?;
            let len = packet.bytes.len();
            let address = packet.bytes.as_ptr() as usize;
            let accepted = self.call(|env| {
                if cached
                    .as_ref()
                    .is_none_or(|view| view.address != address || view.capacity < len)
                {
                    // Kotlin borrows the view during onPacket only. It copies into
                    // a bounded decoder pool before returning and never mutates
                    // or retains the native backing storage.
                    let direct = unsafe {
                        env.new_direct_byte_buffer(packet.bytes.as_ptr().cast_mut(), len)?
                    };
                    *cached = Some(DirectView {
                        address,
                        capacity: len,
                        buffer: env.new_global_ref(direct)?,
                    });
                }
                let view = cached
                    .as_ref()
                    .ok_or(jni::errors::Error::NullPtr("packet view"))?;
                env.call_method(
                    self.callback.as_obj(),
                    "onPacket",
                    "(ILjava/nio/ByteBuffer;IJZ)Z",
                    &[
                        JValue::Int(track as i32),
                        JValue::Object(view.buffer.as_obj()),
                        JValue::Int(len as i32),
                        JValue::Long(packet.pts_us),
                        JValue::Bool(packet.key_frame.into()),
                    ],
                )?
                .z()
            })?;
            if !accepted {
                return Err(io::Error::new(
                    ErrorKind::WouldBlock,
                    "Decoder needs a new key frame",
                ));
            }
            Ok(())
        }
    }

    impl android::Sink for KotlinPackets {
        fn video_format(
            &self,
            codec: VideoCodec,
            width: i32,
            height: i32,
            fps: i32,
        ) -> io::Result<()> {
            self.call(|env| {
                env.call_method(
                    self.callback.as_obj(),
                    "onVideoFormat",
                    "(IIII)V",
                    &[
                        JValue::Int(codec as i32),
                        JValue::Int(width),
                        JValue::Int(height),
                        JValue::Int(fps),
                    ],
                )?
                .v()
            })
        }
        fn audio_format(&self, rate: i32, channels: i32, samples: i32) -> io::Result<()> {
            self.call(|env| {
                env.call_method(
                    self.callback.as_obj(),
                    "onAudioFormat",
                    "(III)V",
                    &[
                        JValue::Int(rate),
                        JValue::Int(channels),
                        JValue::Int(samples),
                    ],
                )?
                .v()
            })
        }
    }

    impl Listener for KotlinPackets {
        fn state(&self, name: &str, detail: &str) {
            let _ = self.call(|env| {
                let name = env.new_string(name)?;
                let detail = env.new_string(detail)?;
                env.call_method(
                    self.callback.as_obj(),
                    "onState",
                    "(Ljava/lang/String;Ljava/lang/String;)V",
                    &[
                        JValue::Object(name.as_ref()),
                        JValue::Object(detail.as_ref()),
                    ],
                )?
                .v()
            });
        }
    }

    #[unsafe(no_mangle)]
    extern "system" fn Java_io_beam_android_rust_BeamNative_startSession(
        env: JNIEnv<'_>,
        _: JObject<'_>,
        id: jlong,
        host: JString<'_>,
        display: jint,
        formats: jint,
        view_only: jboolean,
        callback: JObject<'_>,
    ) {
        boundary(env, Some(id), "start_session", (), |env| {
            let host = read(env, &host)?;
            let listener = Arc::new(KotlinPackets {
                vm: env.get_java_vm()?,
                callback: env.new_global_ref(callback)?,
                views: [Mutex::new(None), Mutex::new(None)],
            });
            lookup(id)?.start_session(&host, display, formats, view_only != 0, listener)
        });
    }

    #[unsafe(no_mangle)]
    extern "system" fn Java_io_beam_android_rust_BeamNative_requestIdr(
        env: JNIEnv<'_>,
        _: JObject<'_>,
        id: jlong,
    ) {
        boundary(env, Some(id), "request_idr", (), |_| {
            lookup(id)?.while_session(|_| android::request_keyframe());
            Ok(())
        });
    }

    #[unsafe(no_mangle)]
    extern "system" fn Java_io_beam_android_rust_BeamNative_videoMetrics(
        env: JNIEnv<'_>,
        _: JObject<'_>,
        id: jlong,
        decoder: JString<'_>,
        hardware: jboolean,
        width: jint,
        height: jint,
        count: jlong,
        decode_us: jlong,
    ) {
        boundary(env, Some(id), "video_metrics", (), |env| {
            let decoder = read(env, &decoder)?;
            lookup(id)?.while_session(|session| {
                session.metrics(DisplayMetrics {
                    decoder,
                    hardware_decoder: hardware != 0,
                    surface_width: width,
                    surface_height: height,
                    rendered_frames: count.max(0) as u64,
                    decode_us: decode_us.clamp(0, 1_000_000) as u64,
                })
            });
            Ok(())
        });
    }

    #[unsafe(no_mangle)]
    extern "system" fn Java_io_beam_android_rust_BeamNative_sessionCommand(
        env: JNIEnv<'_>,
        _: JObject<'_>,
        id: jlong,
        kind: JString<'_>,
        value: JString<'_>,
    ) -> jstring {
        boundary(env, Some(id), "session_command", ptr::null_mut(), |env| {
            let kind = read(env, &kind)?;
            let value = Zeroizing::new(read(env, &value)?);
            let api = lookup(id)?
                .while_session(crate::transport::Session::api)
                .ok_or_else(|| io::Error::other("Нет активного сеанса"))?;
            match runtime()?.block_on(api.command(&kind, &value))? {
                Some(text) => string(env, &text),
                None => Ok(ptr::null_mut()),
            }
        })
    }

    #[unsafe(no_mangle)]
    extern "system" fn Java_io_beam_android_rust_BeamNative_sessionStats(
        env: JNIEnv<'_>,
        _: JObject<'_>,
        id: jlong,
    ) -> jstring {
        boundary(
            env,
            Some(id),
            "session_stats",
            ptr::null_mut(),
            |env| match lookup(id)?.while_session(crate::transport::Session::statistics) {
                Some(sample) => json(env, &sample),
                None => Ok(ptr::null_mut()),
            },
        )
    }

    #[unsafe(no_mangle)]
    extern "system" fn Java_io_beam_android_rust_BeamNative_sendText(
        env: JNIEnv<'_>,
        _: JObject<'_>,
        id: jlong,
        value: JString<'_>,
    ) -> jboolean {
        boundary(env, Some(id), "send_text", 0, |env| {
            let value = Zeroizing::new(read(env, &value)?);
            Ok(lookup(id)?
                .while_session(|session| session.desktop_allowed() && android::text(&value))
                .unwrap_or(false)
                .into())
        })
    }

    #[unsafe(no_mangle)]
    extern "system" fn Java_io_beam_android_rust_BeamNative_input(
        env: JNIEnv<'_>,
        _: JObject<'_>,
        id: jlong,
        kind: jint,
        a: jint,
        b: jint,
        c: jint,
    ) -> jboolean {
        boundary(env, Some(id), "input", 0, |_| {
            Ok(lookup(id)?
                .while_session(|session| {
                    session.desktop_allowed()
                        && match kind {
                            0 => {
                                android::pointer(a.clamp(0, 32766) as i16, b.clamp(0, 32766) as i16)
                            }
                            1 if (1..=5).contains(&b) => android::mouse_button(a != 0, b),
                            2 if (1..=255).contains(&b) => {
                                android::keyboard(a != 0, (0x8000_u16 | b as u16) as i16, c as u8)
                            }
                            3 => android::motion(
                                a.clamp(-32767, 32767) as i16,
                                b.clamp(-32767, 32767) as i16,
                            ),
                            4 => android::scroll(
                                a.clamp(-32767, 32767) as i16,
                                b.clamp(-32767, 32767) as i16,
                            ),
                            _ => false,
                        }
                })
                .unwrap_or(false)
                .into())
        })
    }

    #[unsafe(no_mangle)]
    extern "system" fn Java_io_beam_android_rust_BeamNative_gamepad(
        env: JNIEnv<'_>,
        _: JObject<'_>,
        id: jlong,
        buttons: jint,
        lx: jint,
        ly: jint,
        rx: jint,
        ry: jint,
        lt: jint,
        rt: jint,
        kind: jint,
    ) -> jboolean {
        boundary(env, Some(id), "gamepad", 0, |_| {
            Ok(lookup(id)?
                .while_session(|_| {
                    let axes = [lx, ly, rx, ry].map(|axis| axis.clamp(-32767, 32767) as i16);
                    let triggers = [lt, rt].map(|axis| axis.clamp(0, 255) as u8);
                    android::gamepad(buttons, axes, triggers, kind.clamp(0, 3) as u8)
                })
                .unwrap_or(false)
                .into())
        })
    }
}
