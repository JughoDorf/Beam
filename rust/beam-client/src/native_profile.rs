use std::{
    ffi::c_void,
    fs::{self, File, OpenOptions},
    io::{Error, ErrorKind, Read, Write},
    os::windows::ffi::OsStrExt,
    path::Path,
    ptr, slice,
    time::{SystemTime, UNIX_EPOCH},
};

use beam_protocol::{Result, valid_client_id};
use serde::{Deserialize, Serialize};
use zeroize::{Zeroize, Zeroizing};

use crate::profiles::{Profile, SavedConnection};

const MAGIC: &[u8] = b"BeamProfile\0\x01";
const MAX_BYTES: usize = 32 * 1024 * 1024;
const UI_FORBIDDEN: u32 = 1;
const MOVEFILE_WRITE_THROUGH: u32 = 8;
const MOVEFILE_REPLACE_EXISTING: u32 = 1;

#[repr(C)]
struct Blob {
    len: u32,
    data: *mut u8,
}

impl Blob {
    fn from_bytes(bytes: &[u8]) -> Result<Self> {
        Ok(Self {
            len: bytes.len().try_into()?,
            data: bytes.as_ptr().cast_mut(),
        })
    }
}

struct LocalBlob(Blob);

impl LocalBlob {
    fn empty() -> Self {
        Self(Blob {
            len: 0,
            data: ptr::null_mut(),
        })
    }

    fn bytes(&self) -> &[u8] {
        if self.0.data.is_null() || self.0.len == 0 {
            return &[];
        }
        unsafe { slice::from_raw_parts(self.0.data, self.0.len as usize) }
    }
}

impl Drop for LocalBlob {
    fn drop(&mut self) {
        if !self.0.data.is_null() {
            unsafe {
                slice::from_raw_parts_mut(self.0.data, self.0.len as usize).zeroize();
                LocalFree(self.0.data.cast());
            }
        }
    }
}

#[link(name = "crypt32")]
unsafe extern "system" {
    fn CryptProtectData(
        input: *const Blob,
        description: *const u16,
        entropy: *const Blob,
        reserved: *mut c_void,
        prompt: *const c_void,
        flags: u32,
        output: *mut Blob,
    ) -> i32;
    fn CryptUnprotectData(
        input: *const Blob,
        description: *mut *mut u16,
        entropy: *const Blob,
        reserved: *mut c_void,
        prompt: *const c_void,
        flags: u32,
        output: *mut Blob,
    ) -> i32;
}

#[link(name = "kernel32")]
unsafe extern "system" {
    fn LocalFree(memory: *mut c_void) -> *mut c_void;
    fn MoveFileExW(source: *const u16, destination: *const u16, flags: u32) -> i32;
}

#[derive(Serialize, Deserialize)]
struct ProtectedProfile {
    id: String,
    name: String,
    routes: Vec<(String, u16)>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    server_pin: Option<Zeroizing<String>>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    client_id: Option<Zeroizing<String>>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    client_cert: Option<Zeroizing<String>>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    client_key: Option<Zeroizing<String>>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    beam_id: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    beam_invitation: Option<Zeroizing<String>>,
}

pub fn save(path: &Path, connection: SavedConnection) -> Result<()> {
    save_pairing(path, connection, false)
}

pub fn save_pairing(path: &Path, connection: SavedConnection, replace: bool) -> Result<()> {
    let mut fields = ProtectedProfile::host(connection.host);
    if fields.server_pin.is_none() {
        return Err(invalid_profile().into());
    }
    fields.client_id = Some(connection.client_id);
    fields.client_cert = Some(connection.client_cert);
    fields.client_key = Some(connection.client_key);
    write(path, fields, replace)
}

pub fn remember_signed_out(path: &Path, host: Profile) -> Result<()> {
    let mut fields = ProtectedProfile::host(host);
    fields.server_pin = None;
    write(path, fields, true)
}

impl ProtectedProfile {
    fn host(host: Profile) -> Self {
        Self {
            id: host.id,
            name: host.name,
            routes: host.routes,
            server_pin: host.server_pin,
            client_id: None,
            client_cert: None,
            client_key: None,
            beam_id: host.beam_id,
            beam_invitation: host.beam_invitation.map(|invitation| invitation.encoded),
        }
    }
}

fn write(path: &Path, fields: ProtectedProfile, replace: bool) -> Result<()> {
    let bytes = Zeroizing::new(serde_json::to_vec(&fields)?);
    let input = Blob::from_bytes(&bytes)?;
    let entropy = Blob::from_bytes(MAGIC)?;
    let mut output = LocalBlob::empty();
    let ok = unsafe {
        CryptProtectData(
            &input,
            ptr::null(),
            &entropy,
            ptr::null_mut(),
            ptr::null(),
            UI_FORBIDDEN,
            &mut output.0,
        )
    };
    if ok == 0 {
        return Err(Error::last_os_error().into());
    }
    let encrypted = output.bytes();
    if encrypted.is_empty() || encrypted.len() > MAX_BYTES - MAGIC.len() {
        return Err(invalid_profile().into());
    }
    publish(path, encrypted, replace)
}

pub fn load(path: &Path, selector: Option<&str>) -> Result<SavedConnection> {
    let (host, fields) = read(path, selector)?;
    let (Some(client_id), Some(client_cert), Some(client_key)) =
        (fields.client_id, fields.client_cert, fields.client_key)
    else {
        return Err(Error::new(ErrorKind::NotFound, "Войдите на компьютер Beam").into());
    };
    Ok(SavedConnection {
        host,
        client_id,
        client_cert,
        client_key,
    })
}

pub fn inspect(path: &Path) -> Result<Profile> {
    read(path, None).map(|(profile, _)| profile)
}

fn read(path: &Path, selector: Option<&str>) -> Result<(Profile, ProtectedProfile)> {
    let mut bytes = Vec::new();
    File::open(path)?
        .take(MAX_BYTES as u64 + 1)
        .read_to_end(&mut bytes)?;
    if bytes.len() > MAX_BYTES {
        return Err(invalid_profile().into());
    }
    let encrypted = bytes
        .strip_prefix(MAGIC)
        .filter(|rest| !rest.is_empty())
        .ok_or_else(invalid_profile)?;
    let input = Blob::from_bytes(encrypted)?;
    let entropy = Blob::from_bytes(MAGIC)?;
    let mut output = LocalBlob::empty();
    let ok = unsafe {
        CryptUnprotectData(
            &input,
            ptr::null_mut(),
            &entropy,
            ptr::null_mut(),
            ptr::null(),
            UI_FORBIDDEN,
            &mut output.0,
        )
    };
    if ok == 0 {
        return Err(Error::new(
            ErrorKind::PermissionDenied,
            "Windows не смогла открыть защищённый профиль Beam",
        )
        .into());
    }
    let mut fields: ProtectedProfile =
        serde_json::from_slice(output.bytes()).map_err(|_| invalid_profile())?;
    let has_credentials = match (
        &fields.server_pin,
        &fields.client_id,
        &fields.client_cert,
        &fields.client_key,
    ) {
        (Some(_), Some(id), Some(cert), Some(key)) => {
            valid_client_id(id) && !cert.is_empty() && !key.is_empty()
        }
        (None, None, None, None) => true,
        _ => false,
    };
    if !has_credentials || fields.routes.is_empty() || fields.routes.len() > 4 {
        return Err(invalid_profile().into());
    }
    if selector.is_some_and(|selector| fields.id != selector && fields.name != selector) {
        return Err(Error::new(ErrorKind::NotFound, "В этом файле сохранён другой хост").into());
    }
    let invitation = fields
        .beam_invitation
        .as_deref()
        .map(|text| crate::invitation::Invitation::parse(text))
        .transpose()
        .map_err(|_| invalid_profile())?;
    if let Some(invitation) = &invitation {
        if fields.beam_id.is_some()
            || fields.routes.len() != 1
            || fields.routes[0].0 != invitation.address.ip().to_string()
            || fields.routes[0].1 != invitation.address.port()
        {
            return Err(invalid_profile().into());
        }
    }
    let host = Profile {
        id: std::mem::take(&mut fields.id),
        name: std::mem::take(&mut fields.name),
        routes: std::mem::take(&mut fields.routes),
        server_pin: fields.server_pin.take(),
        beam_id: fields.beam_id.take(),
        beam_invitation: invitation,
    };
    Ok((host, fields))
}

fn invalid_profile() -> Error {
    Error::new(
        ErrorKind::InvalidData,
        "Некорректный защищённый профиль Beam",
    )
}

fn publish(path: &Path, encrypted: &[u8], replace: bool) -> Result<()> {
    let path = std::path::absolute(path)?;
    let stamp = SystemTime::now().duration_since(UNIX_EPOCH)?.as_nanos();
    let temporary = path.with_extension(format!("{}.{}.tmp", std::process::id(), stamp));
    let mut file = OpenOptions::new()
        .write(true)
        .create_new(true)
        .open(&temporary)?;
    let result = file
        .write_all(MAGIC)
        .and_then(|()| file.write_all(encrypted))
        .and_then(|()| file.sync_all());
    drop(file);
    let result = result.and_then(|()| {
        let source: Vec<u16> = temporary.as_os_str().encode_wide().chain([0]).collect();
        let target: Vec<u16> = path.as_os_str().encode_wide().chain([0]).collect();
        let flags = MOVEFILE_WRITE_THROUGH
            | if replace {
                MOVEFILE_REPLACE_EXISTING
            } else {
                0
            };
        if unsafe { MoveFileExW(source.as_ptr(), target.as_ptr(), flags) } == 0 {
            Err(Error::last_os_error())
        } else {
            Ok(())
        }
    });
    if result.is_err() {
        let _ = fs::remove_file(&temporary);
    }
    Ok(result?)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::invitation::{Invitation, tests::fixture_link};

    #[test]
    fn invitation_survives_protected_profile_round_trip() -> Result<()> {
        let link = fixture_link();
        let invitation = Invitation::parse(&link)?;
        let path = std::env::temp_dir().join(format!(
            "beam-invite-test-{}-{}.beamprofile",
            std::process::id(),
            SystemTime::now().duration_since(UNIX_EPOCH)?.as_nanos()
        ));
        let connection = SavedConnection {
            host: Profile {
                id: "fixture".into(),
                name: "Beam fixture".into(),
                routes: vec![(
                    invitation.address.ip().to_string(),
                    invitation.address.port(),
                )],
                server_pin: Some(Zeroizing::new("fixture certificate".into())),
                beam_id: None,
                beam_invitation: Some(invitation),
            },
            client_id: Zeroizing::new("ab12".into()),
            client_cert: Zeroizing::new("fixture client certificate".into()),
            client_key: Zeroizing::new("fixture client key".into()),
        };
        save(&path, connection)?;
        let result = (|| -> Result<_> {
            let bytes = fs::read(&path)?;
            assert!(
                !bytes
                    .windows(link.len())
                    .any(|part| part == link.as_bytes())
            );
            let loaded = load(&path, Some("fixture"))?;
            assert_eq!(
                loaded
                    .host
                    .beam_invitation
                    .as_ref()
                    .unwrap()
                    .encoded
                    .as_str(),
                link
            );
            remember_signed_out(&path, loaded.host.clone())?;
            assert!(load(&path, Some("fixture")).is_err());
            let signed_out = inspect(&path)?;
            assert!(signed_out.server_pin.is_none());
            assert_eq!(signed_out.routes, loaded.host.routes);
            assert_eq!(signed_out.beam_invitation.unwrap().encoded.as_str(), link);
            let mut replacement = loaded;
            replacement.client_id = Zeroizing::new("bc34".into());
            save_pairing(&path, replacement, true)?;
            assert_eq!(load(&path, Some("fixture"))?.client_id.as_str(), "bc34");
            Ok(())
        })();
        let _ = fs::remove_file(path);
        result
    }
}
