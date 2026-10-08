// Beam uses EasyTier's mobile IP tunnel directly, without Tauri or a WebView.
use easytier::{
    common::config::{ConfigFileControl, TomlConfigLoader},
    instance_manager::NetworkInstanceManager,
};
use jni::{objects::{GlobalRef, JClass, JObject, JString, JValue}, sys::{jboolean, jint, jstring}, JNIEnv};
use std::sync::{Arc, LazyLock, Mutex};

struct Tunnel {
    manager: NetworkInstanceManager,
    id: Option<uuid::Uuid>,
    runtime: tokio::runtime::Runtime,
}
static TUNNEL: LazyLock<Mutex<Tunnel>> = LazyLock::new(|| Mutex::new(Tunnel {
    manager: NetworkInstanceManager::new(), id: None,
    runtime: tokio::runtime::Builder::new_multi_thread().worker_threads(2).enable_all().build().unwrap(),
}));

#[unsafe(no_mangle)]
pub extern "system" fn Java_com_limelight_beam_BeamEasyTierNative_start(
    mut env: JNIEnv, _: JClass, config: JString, service: JObject,
) -> jboolean {
    let Ok(text) = env.get_string(&config) else { return 0 };
    let Ok(cfg) = TomlConfigLoader::new_from_str(&String::from(text)) else { return 0 };
    let Ok(vm) = env.get_java_vm() else { return 0 };
    let Ok(service): Result<GlobalRef, _> = env.new_global_ref(service) else { return 0 };
    let mut tunnel = TUNNEL.lock().unwrap();
    if tunnel.id.is_some() { return 0 }
    // Called for each outer UDP/TCP socket before it connects. Video sockets
    // remain routed through the Android VPN interface.
    easytier::common::android_socket::set_protector(Some(Arc::new(move |fd| {
        let Ok(mut env) = vm.attach_current_thread() else { return false };
        env.call_method(service.as_obj(), "protect", "(I)Z", &[JValue::Int(fd)])
            .and_then(|result| result.z()).unwrap_or(false)
    })));
    match tunnel.manager.run_network_instance(cfg, false, ConfigFileControl::STATIC_CONFIG) {
        Ok(id) => { tunnel.id = Some(id); 1 }
        Err(_) => { easytier::common::android_socket::set_protector(None); 0 }
    }
}

#[unsafe(no_mangle)]
pub extern "system" fn Java_com_limelight_beam_BeamEasyTierNative_attach(
    _: JNIEnv, _: JClass, fd: jint,
) -> jboolean {
    // rust-tun is configured with close_fd_on_drop(false). Java retains the
    // ParcelFileDescriptor until stop() joins the native instance thread.
    let tunnel = TUNNEL.lock().unwrap();
    tunnel.id.and_then(|id| tunnel.manager.set_tun_fd(&id, fd).ok()).map(|_| 1).unwrap_or(0)
}

#[unsafe(no_mangle)]
pub extern "system" fn Java_com_limelight_beam_BeamEasyTierNative_stop(_: JNIEnv, _: JClass) {
    let mut tunnel = TUNNEL.lock().unwrap();
    if let Some(id) = tunnel.id.take() { let _ = tunnel.manager.delete_network_instance(vec![id]); }
    easytier::common::android_socket::set_protector(None);
}

#[unsafe(no_mangle)]
pub extern "system" fn Java_com_limelight_beam_BeamEasyTierNative_status(
    mut env: JNIEnv, _: JClass, target: JString,
) -> jstring {
    let target = env.get_string(&target).map(String::from).unwrap_or_default();
    let tunnel = TUNNEL.lock().unwrap();
    let mut result = serde_json::json!({"running": tunnel.id.is_some(), "server_connected": false});
    if let Some(id) = tunnel.id {
        if let Some(instance) = tunnel.manager.iter().find(|entry| *entry.key() == id) {
            result["running"] = instance.is_easytier_running().into();
            result["failed"] = (!instance.is_easytier_running() || instance.get_latest_error_msg().is_some()).into();
        }
        let info = tunnel.runtime.block_on(async {
            tokio::time::timeout(std::time::Duration::from_secs(1), tunnel.manager.get_network_info(&id)).await
        }).ok().flatten();
        if let Some(info) = info {
            result["running"] = info.running.into();
            result["failed"] = info.error_msg.is_some().into();
            if let Some(node) = info.my_node_info {
                if let Some(ip) = node.virtual_ipv4.and_then(|ip| ip.address) { result["ipv4"] = ip.to_string().into(); }
            }
            for pair in &info.peer_route_pairs {
                let Some(route) = &pair.route else { continue };
                if route.ipv4_addr.as_ref().and_then(|ip| ip.address).map(|ip| ip.to_string()).as_deref() != Some(&target) { continue }
                result["server_connected"] = true.into();
                result["direct"] = (route.cost == 1).into();
                result["ping"] = pair.get_latency_ms().map(|v| format!("{v:.1}")).unwrap_or_default().into();
                result["probe_loss"] = pair.get_loss_rate().map(|v| format!("{:.1}%", v * 100.0)).unwrap_or_default().into();
                result["transport"] = pair.get_conn_protos().unwrap_or_default().join(",").into();
            }
        }
    }
    // Never expose TOML, events, account data or the invitation key through JNI.
    env.new_string(result.to_string()).map(|s| s.into_raw()).unwrap_or(std::ptr::null_mut())
}
