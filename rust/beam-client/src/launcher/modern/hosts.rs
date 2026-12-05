use std::{fs, io::ErrorKind, path::PathBuf};

use beam_client_core::wol::parse_mac;
pub(super) use beam_client_core::wol::wake;

use super::super::{Result, managed_profile_path, profile_directory};

fn record(id: &str, extension: &str) -> Result<PathBuf> {
    Ok(managed_profile_path(&profile_directory()?, id).with_extension(extension))
}

pub(super) fn forgotten(id: &str) -> bool {
    record(id, "forgotten").is_ok_and(|path| path.is_file())
}

pub(super) fn remember(id: &str) -> Result<()> {
    remove_if_present(record(id, "forgotten")?)
}

pub(super) fn forget(id: &str) -> Result<()> {
    let directory = profile_directory()?;
    fs::create_dir_all(&directory)?;
    // A marker stops the same Qt-imported profile or mDNS response from
    // immediately restoring a host the user explicitly removed.
    fs::write(record(id, "forgotten")?, [])?;
    for entry in fs::read_dir(directory)? {
        let path = entry?.path();
        if path
            .extension()
            .is_some_and(|ext| ext.eq_ignore_ascii_case("beamprofile"))
            && crate::native_profile::inspect(&path).is_ok_and(|profile| profile.id == id)
        {
            remove_if_present(path)?;
        }
    }
    remove_if_present(record(id, "wake")?)
}

fn remove_if_present(path: PathBuf) -> Result<()> {
    match fs::remove_file(path) {
        Err(error) if error.kind() == ErrorKind::NotFound => Ok(()),
        result => Ok(result?),
    }
}

pub(super) fn cached_wake_address(id: &str) -> Option<[u8; 6]> {
    let data = fs::read(record(id, "wake").ok()?).ok()?;
    data.try_into().ok()
}

pub(super) fn remember_wake_address(id: &str, advertised: &str) -> Option<[u8; 6]> {
    let mac = parse_mac(advertised)?;
    if cached_wake_address(id) != Some(mac)
        && let Ok(path) = record(id, "wake")
        && let Some(directory) = path.parent()
    {
        let _ = fs::create_dir_all(directory).and_then(|()| fs::write(&path, mac));
    }
    Some(mac)
}
