use std::{collections::HashMap, slice};

use rustls::pki_types::{CertificateDer, pem::PemObject};

#[derive(Default)]
struct Registry {
    certificates: HashMap<Vec<u8>, usize>,
}

impl Registry {
    fn insert(&mut self, pem: &[u8], slot: usize) -> bool {
        let Ok(cert) = CertificateDer::from_pem_slice(pem) else {
            return false;
        };
        let index = self
            .certificates
            .entry(cert.as_ref().to_vec())
            .or_insert(slot);
        *index == slot
    }

    fn find(&self, leaf: &[u8]) -> Option<usize> {
        self.certificates.get(leaf).copied()
    }
}

#[unsafe(no_mangle)]
extern "C" fn beam_paired_certificates_new() -> *mut Registry {
    Box::into_raw(Box::new(Registry::default()))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_paired_certificates_free(registry: *mut Registry) {
    if !registry.is_null() {
        drop(unsafe { Box::from_raw(registry) });
    }
}

// Inputs are borrowed for the duration of a call. The registry owns the decoded
// certificates but the caller owns the metadata associated with each slot.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_paired_certificates_insert(
    registry: &mut Registry,
    pem: *const u8,
    len: usize,
    slot: usize,
) -> bool {
    !pem.is_null()
        && (1..=isize::MAX as usize).contains(&len)
        && registry.insert(unsafe { slice::from_raw_parts(pem, len) }, slot)
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_paired_certificates_find(
    registry: &Registry,
    leaf: *const u8,
    len: usize,
) -> usize {
    if leaf.is_null() || !(1..=isize::MAX as usize).contains(&len) {
        return usize::MAX;
    }
    registry
        .find(unsafe { slice::from_raw_parts(leaf, len) })
        .unwrap_or(usize::MAX)
}

#[cfg(test)]
mod tests {
    use super::*;

    const FIRST: &[u8] = b"-----BEGIN CERTIFICATE-----\nMAMCAQE=\n-----END CERTIFICATE-----\n";
    const SECOND: &[u8] = b"-----BEGIN CERTIFICATE-----\nMAMCAQI=\n-----END CERTIFICATE-----\n";

    #[test]
    fn preserves_first_matching_record_and_accepts_windows_pem_line_endings() {
        let mut registry = Registry::default();
        assert!(registry.insert(FIRST, 0));
        assert!(!registry.insert(b"unreadable certificate", 1));
        assert!(!registry.insert(FIRST, 1));
        let windows = String::from_utf8_lossy(SECOND).replace('\n', "\r\n");
        assert!(registry.insert(windows.as_bytes(), 1));
        assert_eq!(registry.find(b"\x30\x03\x02\x01\x01"), Some(0));
        assert_eq!(registry.find(b"\x30\x03\x02\x01\x02"), Some(1));
        assert_eq!(registry.find(b"\x30\x03\x02\x01\x03"), None);
        assert_eq!(registry.find(b"\x30\x03\x02\x01\x02\0"), None);
    }
}
